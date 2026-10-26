#include "sp/session/ExternalSession.h"

#include <QProcess>
#include <QProcessEnvironment>
#include <QTimer>

#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif

namespace sp {

namespace {

constexpr int kKillAfterMs = 3000;
constexpr int kReapOnDestroyMs = 2000;

QString quoted(const QString& arg)
{
    if (arg.isEmpty())
        return QStringLiteral("\"\"");
    if (arg.contains(QLatin1Char(' ')) || arg.contains(QLatin1Char('\t')) || arg.contains(QLatin1Char('"')))
        return QLatin1Char('"') + QString(arg).replace(QLatin1String("\""), QLatin1String("\\\"")) + QLatin1Char('"');
    return arg;
}

#ifdef Q_OS_WIN
struct CloseTarget
{
    DWORD pid;
    int posted;
};

BOOL CALLBACK closeVisibleWindowsOf(HWND hwnd, LPARAM lParam)
{
    auto* target = reinterpret_cast<CloseTarget*>(lParam);
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid == target->pid && IsWindowVisible(hwnd) && PostMessageW(hwnd, WM_CLOSE, 0, 0))
        ++target->posted;
    return TRUE;
}

// WM_CLOSE to every visible top-level window of `pid`; returns how many were posted.
int postCloseToWindows(qint64 pid)
{
    CloseTarget target{DWORD(pid), 0};
    EnumWindows(closeVisibleWindowsOf, reinterpret_cast<LPARAM>(&target));
    return target.posted;
}
#endif

} // namespace

ExternalSession::ExternalSession(QString scrcpyPath, QString serial, SessionOptions options, bool forceWireless,
                                 QObject* parent)
    : QObject(parent)
    , m_scrcpyPath(std::move(scrcpyPath))
    , m_serial(std::move(serial))
    , m_options(std::move(options))
    , m_forceWireless(forceWireless)
{
}

ExternalSession::~ExternalSession()
{
    if (!m_proc)
        return;
    disconnect(m_proc, nullptr, this, nullptr); // no signals from a half-destroyed object
    if (m_proc->state() != QProcess::NotRunning) {
        m_proc->kill();
        m_proc->waitForFinished(kReapOnDestroyMs);
    }
}

void ExternalSession::setPrefixArgs(const QStringList& prefixArgs)
{
    m_prefixArgs = prefixArgs;
}

void ExternalSession::setAdbPath(const QString& adbPath)
{
    m_adbPath = adbPath;
}

bool ExternalSession::isRunning() const
{
    return m_proc && m_proc->state() != QProcess::NotRunning;
}

void ExternalSession::start()
{
    if (isRunning())
        return;
    if (m_proc) { // a previous, finished run
        disconnect(m_proc, nullptr, this, nullptr);
        m_proc->deleteLater();
    }
    m_partial.clear();

    auto* proc = new QProcess(this);
    m_proc = proc;
    const QStringList cliArgs = m_options.toScrcpyCliArgs(m_serial, m_forceWireless);
    proc->setProgram(m_scrcpyPath);
    proc->setArguments(m_prefixArgs + cliArgs);
    proc->setProcessChannelMode(QProcess::MergedChannels);
    if (!m_adbPath.isEmpty()) {
        QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
        env.insert(QStringLiteral("ADB"), m_adbPath);   // scrcpy runs this adb instead of the first one on PATH
        proc->setProcessEnvironment(env);
    }
#ifdef Q_OS_WIN
    // No console window; scrcpy's own SDL window is unaffected.
    proc->setCreateProcessArgumentsModifier(
        [](QProcess::CreateProcessArguments* a) { a->flags |= CREATE_NO_WINDOW; });
#endif

    connect(proc, &QProcess::readyReadStandardOutput, this, &ExternalSession::readOutput);
    connect(proc, &QProcess::started, this, &ExternalSession::started);
    connect(proc, &QProcess::finished, this, [this](int code, QProcess::ExitStatus status) {
        readOutput();
        flushPartialLine();
        emit exited(status == QProcess::NormalExit ? code : -1, false);
    });
    connect(proc, &QProcess::errorOccurred, this, [this, proc](QProcess::ProcessError error) {
        if (error != QProcess::FailedToStart)
            return; // crashes and kills still end in finished()
        emit log(QStringLiteral("scrcpy failed to start: %1").arg(proc->errorString()));
        emit exited(-1, true);
    });

    emit log(QStringLiteral("$ ") + displayCommand(cliArgs));
    proc->start();
}

void ExternalSession::stop()
{
    if (!isRunning())
        return;
    QProcess* proc = m_proc;
#ifdef Q_OS_WIN
    if (postCloseToWindows(proc->processId()) == 0)
        proc->terminate(); // no window yet (or none visible): WM_CLOSE to the main thread
#else
    proc->terminate(); // SIGTERM
#endif
    QTimer::singleShot(kKillAfterMs, proc, [proc] {
        if (proc->state() != QProcess::NotRunning)
            proc->kill();
    });
}

void ExternalSession::readOutput()
{
    if (!m_proc)
        return;
    m_partial += m_proc->readAllStandardOutput();
    qsizetype newline;
    while ((newline = m_partial.indexOf('\n')) >= 0) {
        QByteArray line = m_partial.left(newline);
        m_partial.remove(0, newline + 1);
        if (line.endsWith('\r'))
            line.chop(1);
        if (!line.trimmed().isEmpty())
            emit log(QString::fromUtf8(line));
    }
}

void ExternalSession::flushPartialLine()
{
    const QByteArray rest = m_partial.trimmed();
    m_partial.clear();
    if (!rest.isEmpty())
        emit log(QString::fromUtf8(rest));
}

QString ExternalSession::displayCommand(const QStringList& args) const
{
    QStringList parts{QStringLiteral("scrcpy")};
    for (const QString& arg : args)
        parts.append(quoted(arg));
    return parts.join(QLatin1Char(' '));
}

} // namespace sp
