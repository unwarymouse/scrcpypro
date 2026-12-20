#include "sp/adb/AdbClient.h"

#include <QCoreApplication>
#include <QDeadlineTimer>
#include <QFileInfo>
#include <QMetaObject>
#include <QProcess>
#include <QThread>
#include <QTimer>

#include <memory>

#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif

namespace sp {

namespace {

constexpr int kReapAfterKillMs = 2000;
constexpr int kTunnelRemovalGraceMs = 2000;

// Shared setup for every child: never let a console window flash on Windows.
void prepareProcess(QProcess* proc, const QString& program, const QStringList& args)
{
    proc->setProgram(program);
    proc->setArguments(args);
#ifdef Q_OS_WIN
    proc->setCreateProcessArgumentsModifier(
        [](QProcess::CreateProcessArguments* a) { a->flags |= CREATE_NO_WINDOW; });
#endif
}

QString normalized(const QByteArray& bytes)
{
    QString s = QString::fromUtf8(bytes);
    s.replace(QLatin1String("\r\n"), QLatin1String("\n"));
    return s;
}

void collectOutput(QProcess* proc, AdbResult& result)
{
    // Timeout-vs-exit race: the timeout can fire (and kill()) after the child already exited on its
    // own but before finished() was delivered; kill() on an exited child changes nothing, so a normal
    // exit status means it was NOT our kill that ended it: report the real result, not a timeout.
    // (NormalExit is also what a process that has not finished reports: a kill that was not reaped
    // in time stays a timeout.)
    if (result.timedOut && proc->state() == QProcess::NotRunning && proc->exitStatus() == QProcess::NormalExit)
        result.timedOut = false;
    result.stdOut = normalized(proc->readAllStandardOutput());
    result.stdErr = normalized(proc->readAllStandardError());
    if (!result.timedOut && proc->exitStatus() == QProcess::NormalExit)
        result.exitCode = proc->exitCode();
    else
        result.exitCode = -1;
}

QString quoted(const QString& arg)
{
    if (arg.isEmpty())
        return QStringLiteral("\"\"");
    if (arg.contains(QLatin1Char(' ')) || arg.contains(QLatin1Char('\t')) || arg.contains(QLatin1Char('"')))
        return QLatin1Char('"') + QString(arg).replace(QLatin1String("\""), QLatin1String("\\\"")) + QLatin1Char('"');
    return arg;
}

} // namespace

QString AdbResult::combined() const
{
    const QString out = stdOut.trimmed();
    const QString err = stdErr.trimmed();
    if (out.isEmpty())
        return err;
    if (err.isEmpty())
        return out;
    return out + QLatin1Char('\n') + err;
}

AdbClient::AdbClient(QString program, QStringList prefixArgs, QObject* parent)
    : QObject(parent)
    , m_program(std::move(program))
    , m_prefixArgs(std::move(prefixArgs))
{
}

AdbClient::~AdbClient()
{
    // run()'s processes are our children; reap them here instead of letting ~QObject destroy them
    // while running ("Destroyed while process is still running"). Disconnect first: no callback
    // may reach an owner that is itself being destroyed.
    const QList<QProcess*> procs = findChildren<QProcess*>(Qt::FindDirectChildrenOnly);
    for (QProcess* proc : procs) {
        disconnect(proc, nullptr, this, nullptr);
        // A tunnel removal started on the way out (quit while connecting) must get through: the adb
        // server outlives us and would keep the forwarded port taken.
        if (proc->state() != QProcess::NotRunning && proc->arguments().contains(QLatin1String("--remove")))
            proc->waitForFinished(kTunnelRemovalGraceMs);
        if (proc->state() != QProcess::NotRunning) {
            proc->kill();
            proc->waitForFinished(kReapAfterKillMs);
        }
    }
}

QString AdbClient::locateBundledAdb()
{
#ifdef Q_OS_WIN
    const QString exe = QStringLiteral("adb.exe");
#else
    const QString exe = QStringLiteral("adb");
#endif
    const QString dir = QCoreApplication::applicationDirPath();
    const QStringList candidates{dir + QStringLiteral("/adb/") + exe, dir + QLatin1Char('/') + exe};
    for (const QString& candidate : candidates) {
        const QFileInfo info(candidate);
        if (info.isFile() && info.isExecutable())
            return info.absoluteFilePath();
    }
    return QStringLiteral("adb");
}

QString AdbClient::program() const
{
    return m_program;
}

QStringList AdbClient::prefixArgs() const
{
    return m_prefixArgs;
}

void AdbClient::run(const QStringList& args, int timeoutMs, std::function<void(AdbResult)> done)
{
    if (QThread::currentThread() != thread()) {
        // The QProcess must live on this object's thread so `done` runs there.
        QMetaObject::invokeMethod(
            this, [this, args, timeoutMs, done = std::move(done)]() mutable { run(args, timeoutMs, std::move(done)); },
            Qt::QueuedConnection);
        return;
    }

    auto* proc = new QProcess(this);
    prepareProcess(proc, m_program, m_prefixArgs + args);

    struct State
    {
        AdbResult result;
        bool finished = false;
        std::function<void(AdbResult)> done;
    };
    auto state = std::make_shared<State>();
    state->done = std::move(done);

    auto finish = [proc, state] {
        if (state->finished)
            return;
        state->finished = true;
        proc->deleteLater();
        if (state->done)
            state->done(state->result);
    };

    connect(proc, &QProcess::finished, this, [proc, state, finish](int, QProcess::ExitStatus) {
        collectOutput(proc, state->result);
        finish();
    });
    connect(proc, &QProcess::errorOccurred, this, [state, finish](QProcess::ProcessError error) {
        if (error != QProcess::FailedToStart)
            return; // crashes and kills still end in finished()
        state->result.failedToStart = true;
        finish();
    });
    if (timeoutMs > 0) {
        QTimer::singleShot(timeoutMs, proc, [proc, state] {
            if (state->finished || proc->state() == QProcess::NotRunning)
                return;
            state->result.timedOut = true;
            proc->kill(); // finished() follows and delivers the result
        });
    }

    emit commandStarted(displayCommand(args));
    proc->start();
}

AdbResult AdbClient::runSync(const QStringList& args, int timeoutMs)
{
    AdbResult result;
    QProcess proc; // lives in the calling thread
    prepareProcess(&proc, m_program, m_prefixArgs + args);
    emit commandStarted(displayCommand(args));
    const QDeadlineTimer deadline = timeoutMs > 0 ? QDeadlineTimer(timeoutMs) : QDeadlineTimer(QDeadlineTimer::Forever);
    proc.start();
    if (!proc.waitForStarted(int(deadline.remainingTime())) && proc.error() == QProcess::FailedToStart
        && proc.state() == QProcess::NotRunning) {
        result.failedToStart = true;
        return result;
    }
    if (!proc.waitForFinished(int(deadline.remainingTime())) && proc.state() != QProcess::NotRunning) {
        result.timedOut = true;
        proc.kill();
        proc.waitForFinished(kReapAfterKillMs);
    }
    collectOutput(&proc, result);
    return result;
}

QProcess* AdbClient::startLongRunning(const QStringList& args, QObject* parent)
{
    auto* proc = new QProcess(parent);
    prepareProcess(proc, m_program, m_prefixArgs + args);
    proc->setProcessChannelMode(QProcess::MergedChannels);
    emit commandStarted(displayCommand(args));
    proc->start();
    return proc;
}

QString AdbClient::displayCommand(const QStringList& args) const
{
    QStringList parts{QStringLiteral("adb")};
    for (const QString& arg : args)
        parts.append(quoted(arg));
    return parts.join(QLatin1Char(' '));
}

} // namespace sp
