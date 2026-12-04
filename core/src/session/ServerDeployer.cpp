#include "sp/session/ServerDeployer.h"

#include "sp/Version.h"
#include "sp/adb/AdbClient.h"
#include "sp/protocol/Constants.h"

#include <QDeadlineTimer>
#include <QMetaObject>
#include <QRandomGenerator>
#include <QtConcurrent/QtConcurrentRun>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cstring>
#include <mutex>

namespace sp {

namespace {

const QString kLocalhost = QStringLiteral("127.0.0.1");

// Forward mode, FLOW §7b: connect + 1 dummy byte, 100 attempts 100 ms apart (server.c:639-641).
constexpr int kForwardAttempts = 100;
constexpr int kForwardRetryDelayMs = 100;
constexpr int kConnectAttemptMs = 1000;  // one loopback connect to adb's forward listener
constexpr int kDummyByteMs = 2000;
constexpr int kReapAfterKillMs = 2000;

QString describe(const AdbResult& r)
{
    if (r.failedToStart)
        return QStringLiteral("could not start adb");
    if (r.timedOut)
        return QStringLiteral("timed out");
    const QString out = r.combined();
    return out.isEmpty() ? QStringLiteral("exit code %1").arg(r.exitCode)
                         : QStringLiteral("exit code %1: %2").arg(r.exitCode).arg(out);
}

int remainingMs(const QDeadlineTimer& deadline, int cap)
{
    return int(std::clamp<qint64>(deadline.remainingTime(), 1, cap));
}

} // namespace

// One start()'s state, shared by the GUI thread and the socket worker.
//
// The worker blocks in listener/video/control calls WITHOUT holding `mutex`; the GUI thread only
// ever calls shutdown() on those sockets (the documented cross-thread wake, net/Socket.h), and
// always under `mutex`. Every replacement, close or move of a socket also happens under `mutex`,
// so none of them can race a shutdown(). The worker reaches the deployer only through post(),
// which holds `mutex` while `owner` is set; releaseRun() clears `owner` under the same lock
// before the deployer can be destroyed.
struct ServerDeployer::Run : std::enable_shared_from_this<ServerDeployer::Run>
{
    // Fixed at start().
    QString adbProgram;
    QStringList adbPrefix;
    QString serial;
    quint32 scid = 0;
    int portFirst = proto::kPortFirst;
    int portLast = proto::kPortLast;
    bool wantControl = true;
    bool wantAudio = false;

    // Set on the GUI thread before the worker starts; read-only for the worker.
    int port = 0;
    bool forward = false;
    bool tunnelOpen = false;  // GUI thread only: a reverse/forward is registered for this run

    std::atomic<bool> tunnelClaimed{false};  // first to flip it removes the tunnel (worker or GUI)

    std::mutex mutex;
    std::condition_variable cv;
    bool stopRequested = false;  // guarded
    bool workerDone = true;      // guarded
    ServerDeployer* owner = nullptr;  // guarded
    net::Socket listener, video, audio, control;

    // Worker results, read on the GUI thread under `mutex` after the queued hand-back.
    bool ok = false;
    QString error;
    QString deviceName;

    QString socketName() const { return proto::socketName(scid); }

    QStringList removeTunnelArgs() const
    {
        if (forward)
            return {QStringLiteral("-s"), serial, QStringLiteral("forward"), QStringLiteral("--remove"),
                    QStringLiteral("tcp:%1").arg(port)};
        return {QStringLiteral("-s"), serial, QStringLiteral("reverse"), QStringLiteral("--remove"),
                QStringLiteral("localabstract:") + socketName()};
    }

    void requestStop()
    {
        {
            std::lock_guard<std::mutex> lock(mutex);
            stopRequested = true;
            listener.shutdown();
            video.shutdown();
            audio.shutdown();
            control.shutdown();
        }
        cv.notify_all();
    }

    bool stopping()
    {
        std::lock_guard<std::mutex> lock(mutex);
        return stopRequested;
    }

    // Interruptible sleep; false when stop was requested.
    bool sleepMs(int ms)
    {
        std::unique_lock<std::mutex> lock(mutex);
        return !cv.wait_for(lock, std::chrono::milliseconds(ms), [this] { return stopRequested; });
    }

    // Replaces `slot` with a fresh socket unless stopping (a shut-down socket is spent).
    bool fresh(net::Socket& slot)
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (stopRequested)
            return false;
        slot = net::Socket();
        return true;
    }

    void post(std::function<void(ServerDeployer*)> fn)
    {
        std::lock_guard<std::mutex> lock(mutex);
        if (!owner)
            return;
        QMetaObject::invokeMethod(
            owner,
            [guard = QPointer<ServerDeployer>(owner), fn = std::move(fn)] {
                if (guard)
                    fn(guard.data());
            },
            Qt::QueuedConnection);
    }

    void postLog(const QString& line)
    {
        post([self = shared_from_this(), line](ServerDeployer* d) {
            if (d->m_run == self)
                emit d->log(line);
        });
    }

    QString interruptedOr(const QString& message)
    {
        return stopping() ? QStringLiteral("interrupted") : message;
    }

    // FLOW §7a: accept video, then audio, then control, under one 15 s deadline.
    bool acceptReverse()
    {
        const QDeadlineTimer deadline(kSocketDeadlineMs);
        auto acceptInto = [&](net::Socket& slot, const QString& what) {
            // requestStop() wakes this through listener.shutdown().
            std::optional<net::Socket> s = listener.accept(remainingMs(deadline, kSocketDeadlineMs));
            if (!s) {
                error = interruptedOr(deadline.hasExpired()
                                          ? QStringLiteral("timed out after %1 s waiting for the server to connect "
                                                           "the %2 socket")
                                                .arg(kSocketDeadlineMs / 1000)
                                                .arg(what)
                                          : QStringLiteral("accept (%1) failed: %2").arg(what, listener.lastError()));
                return false;
            }
            std::lock_guard<std::mutex> lock(mutex);
            if (stopRequested) {
                error = QStringLiteral("interrupted");
                return false;
            }
            slot = std::move(*s);
            return true;
        };
        if (!acceptInto(video, QStringLiteral("video")))
            return false;
        if (wantAudio && !acceptInto(audio, QStringLiteral("audio")))
            return false;
        if (wantControl && !acceptInto(control, QStringLiteral("control")))
            return false;
        std::lock_guard<std::mutex> lock(mutex);
        listener.close();
        return true;
    }

    // FLOW §7b: connect + dummy byte with retries, then a plain connect for control.
    bool connectForward()
    {
        const QDeadlineTimer deadline(kSocketDeadlineMs);
        bool up = false;
        for (int attempt = 0; attempt < kForwardAttempts && !up && !deadline.hasExpired(); ++attempt) {
            if (attempt > 0 && !sleepMs(kForwardRetryDelayMs))
                break;
            if (!fresh(video))
                break;
            char dummy = 1;
            up = video.connect(kLocalhost, quint16(port), remainingMs(deadline, kConnectAttemptMs))
                 && video.recvAll(&dummy, 1, remainingMs(deadline, kDummyByteMs));
        }
        if (!up) {
            error = interruptedOr(QStringLiteral("could not connect to the server through 127.0.0.1:%1 (%2)")
                                      .arg(port)
                                      .arg(video.lastError()));
            return false;
        }
        if (wantAudio) {   // no dummy byte: only the first socket gets one
            if (!fresh(audio)) {
                error = QStringLiteral("interrupted");
                return false;
            }
            if (!audio.connect(kLocalhost, quint16(port), remainingMs(deadline, kDummyByteMs))) {
                error = interruptedOr(QStringLiteral("could not connect the audio socket (%1)").arg(audio.lastError()));
                return false;
            }
        }
        if (!wantControl)
            return true;
        if (!fresh(control)) {
            error = QStringLiteral("interrupted");
            return false;
        }
        if (!control.connect(kLocalhost, quint16(port), remainingMs(deadline, kDummyByteMs))) {
            error = interruptedOr(QStringLiteral("could not connect the control socket (%1)").arg(control.lastError()));
            return false;
        }
        return true;
    }

    // FLOW §7c: TCP_NODELAY on control, remove the tunnel, read the 64-byte device name.
    bool finishHandshake()
    {
        if (wantControl)
            control.setNoDelay(true);
        // Check and claim in one step under `mutex`: requestStop() sets stopRequested under the same
        // lock, so either we claim before the stop (and remove the tunnel ourselves), or we see the
        // stop and leave the tunnel to releaseRun() without another blocking call. Never both, and
        // never a blocking `adb ... --remove` started after the stop was requested.
        bool claimed = false;
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (stopRequested) {
                error = QStringLiteral("interrupted");
                return false;
            }
            claimed = !tunnelClaimed.exchange(true);
        }
        if (claimed) {
            AdbClient adb(adbProgram, adbPrefix);  // this thread's own client: the GUI one may be gone
            const QStringList args = removeTunnelArgs();
            postLog(QStringLiteral("$ ") + adb.displayCommand(args));
            const AdbResult r = adb.runSync(args, kAdbTimeoutMs);
            if (!r.ok())
                postLog(QStringLiteral("could not remove the tunnel (%1)").arg(describe(r)));
        }
        char name[proto::kDeviceNameLen];
        if (!video.recvAll(name, proto::kDeviceNameLen, kDeviceNameTimeoutMs)) {
            error = interruptedOr(QStringLiteral("could not retrieve device information (%1)").arg(video.lastError()));
            return false;
        }
        name[proto::kDeviceNameLen - 1] = '\0';
        deviceName = QString::fromUtf8(name, qsizetype(std::strlen(name)));
        return true;
    }

    static void work(const std::shared_ptr<Run>& run)
    {
        const bool connected = (run->forward ? run->connectForward() : run->acceptReverse()) && run->finishHandshake();
        {
            std::lock_guard<std::mutex> lock(run->mutex);
            run->ok = connected;
        }
        run->post([run](ServerDeployer* d) { d->onSocketPhaseDone(run); });
        {
            std::lock_guard<std::mutex> lock(run->mutex);
            run->workerDone = true;
        }
        run->cv.notify_all();
    }
};

ServerDeployer::ServerDeployer(AdbClient* adb, QString serial, QString serverJarPath, QObject* parent)
    : QObject(parent)
    , m_adb(adb)
    , m_serial(std::move(serial))
    , m_jarPath(std::move(serverJarPath))
    , m_portFirst(proto::kPortFirst)
    , m_portLast(proto::kPortLast)
{
}

ServerDeployer::~ServerDeployer()
{
    stop();
}

void ServerDeployer::setPortRange(int first, int last)
{
    m_portFirst = first;
    m_portLast = std::max(first, last);
}

QProcess* ServerDeployer::serverProcess() const
{
    return m_process;
}

void ServerDeployer::start(const SessionOptions& options)
{
    if (m_state != State::Idle && m_state != State::Failed && m_state != State::Stopped && m_state != State::Ended) {
        emit log(QStringLiteral("start() ignored: a deployment is already running"));
        return;
    }
    if (m_process) {  // a previous attempt's process (already killed or finished)
        m_process->disconnect(this);
        if (m_process->state() != QProcess::NotRunning) {
            m_process->kill();
            m_process->waitForFinished(kReapAfterKillMs);
        }
        delete m_process;
        m_process = nullptr;
    }
    m_options = options;
    m_partialLine.clear();
    m_lastLines.clear();

    auto run = std::make_shared<Run>();
    run->serial = m_serial;
    run->scid = QRandomGenerator::global()->generate() & 0x7fffffffu;  // random 31-bit, like stock
    run->portFirst = m_portFirst;
    run->portLast = m_portLast;
    run->wantControl = !options.viewOnly;
    run->wantAudio = options.audio;
    run->owner = this;
    if (m_adb) {
        run->adbProgram = m_adb->program();
        run->adbPrefix = m_adb->prefixArgs();
    }
    m_run = run;
    m_state = State::Pushing;
    if (!m_adb) {  // report it asynchronously, like every other failure
        QPointer<ServerDeployer> self(this);
        QMetaObject::invokeMethod(
            this,
            [self, run] {
                if (self && self->isCurrent(run, State::Pushing))
                    self->fail(QStringLiteral("no adb client"));
            },
            Qt::QueuedConnection);
        return;
    }
    push();
}

void ServerDeployer::stop()
{
    if (m_state != State::Idle)
        m_state = State::Stopped;
    releaseRun(true);
    if (!m_process)
        return;
    m_process->disconnect(this);
    if (m_process->state() != QProcess::NotRunning && !m_process->waitForFinished(kStopGraceMs)) {
        emit log(QStringLiteral("killing the server..."));
        m_process->kill();
        m_process->waitForFinished(kReapAfterKillMs);
    }
}

QStringList ServerDeployer::serialArgs(const QStringList& args) const
{
    return QStringList{QStringLiteral("-s"), m_serial} + args;
}

bool ServerDeployer::isCurrent(const std::shared_ptr<Run>& run, State expected) const
{
    return run == m_run && m_state == expected;
}

void ServerDeployer::runAdb(const QStringList& args, State expected, std::function<void(const AdbResult&)> done,
                            const QStringList& undoArgs)
{
    const QStringList full = serialArgs(args);
    emit log(QStringLiteral("$ ") + m_adb->displayCommand(full));
    QPointer<ServerDeployer> self(this);
    QPointer<AdbClient> adb(m_adb);
    std::shared_ptr<Run> run = m_run;
    const QStringList undo = undoArgs.isEmpty() ? QStringList{} : serialArgs(undoArgs);
    auto handle = [self, adb, run, expected, undo, done = std::move(done)](const AdbResult& r) {
        if (!self || !self->isCurrent(run, expected)) {
            // Stopped (or destroyed) while the command ran: undo what it registered.
            if (r.ok() && !undo.isEmpty() && adb)
                adb->run(undo, kAdbTimeoutMs, [](AdbResult) {});
            return;
        }
        done(r);
    };
    // FailedToStart may call back synchronously inside run(); keep every callback asynchronous.
    auto synchronous = std::make_shared<bool>(true);
    const int timeoutMs = args.value(0) == QLatin1String("push") ? kPushTimeoutMs : kAdbTimeoutMs;
    m_adb->run(full, timeoutMs, [self, synchronous, handle](AdbResult r) {
        if (!*synchronous) {
            handle(r);
        } else if (self) {
            QMetaObject::invokeMethod(self.data(), [handle, r] { handle(r); }, Qt::QueuedConnection);
        }
    });
    *synchronous = false;
}

void ServerDeployer::fireAndForget(const QStringList& fullArgs)
{
    if (!m_adb)
        return;
    emit log(QStringLiteral("$ ") + m_adb->displayCommand(fullArgs));
    m_adb->run(fullArgs, kAdbTimeoutMs, [](AdbResult) {});
}

// FLOW §4.
void ServerDeployer::push()
{
    runAdb({QStringLiteral("push"), m_jarPath, QLatin1String(kDeviceJarPath)}, State::Pushing, [this](const AdbResult& r) {
        if (!r.ok()) {
            fail(QStringLiteral("adb push failed (%1)").arg(describe(r)));
            return;
        }
        m_state = State::Tunneling;
        tryReverse(m_run->portFirst);
    });
}

// FLOW §5a: adb reverse, then listen (backlog 1); bind failure -> remove, next port.
void ServerDeployer::tryReverse(int port)
{
    const QString remote = QStringLiteral("localabstract:") + m_run->socketName();
    runAdb(
        {QStringLiteral("reverse"), remote, QStringLiteral("tcp:%1").arg(port)}, State::Tunneling,
        [this, port, remote](const AdbResult& r) {
            const std::shared_ptr<Run> run = m_run;
            if (!r.ok()) {
                emit log(QStringLiteral("'adb reverse' failed, fallback to 'adb forward'"));
                tryForward(run->portFirst);
                return;
            }
            if (run->listener.listen(kLocalhost, quint16(port), 1)) {
                run->port = port;
                run->forward = false;
                run->tunnelOpen = true;
                startServer();
                return;
            }
            emit log(QStringLiteral("could not listen on 127.0.0.1:%1 (%2)").arg(port).arg(run->listener.lastError()));
            run->listener.close();
            runAdb({QStringLiteral("reverse"), QStringLiteral("--remove"), remote}, State::Tunneling,
                   [this, port](const AdbResult&) {
                       const std::shared_ptr<Run> current = m_run;
                       if (port < current->portLast) {
                           tryReverse(port + 1);
                       } else {
                           emit log(QStringLiteral("could not listen on any port in %1..%2, fallback to 'adb forward'")
                                        .arg(current->portFirst)
                                        .arg(current->portLast));
                           tryForward(current->portFirst);
                       }
                   });
        },
        {QStringLiteral("reverse"), QStringLiteral("--remove"), remote});
}

// FLOW §5b: adb forward on the first port that accepts it. --no-rebind: a port adb already forwards (another
// session's tunnel) fails here, like a busy bind, instead of being taken over.
void ServerDeployer::tryForward(int port)
{
    const QString local = QStringLiteral("tcp:%1").arg(port);
    runAdb(
        {QStringLiteral("forward"), QStringLiteral("--no-rebind"), local, QStringLiteral("localabstract:") + m_run->socketName()},
        State::Tunneling,
        [this, port](const AdbResult& r) {
            const std::shared_ptr<Run> run = m_run;
            if (r.ok()) {
                run->port = port;
                run->forward = true;
                run->tunnelOpen = true;
                startServer();
            } else if (port < run->portLast) {
                tryForward(port + 1);
            } else {
                fail(QStringLiteral("adb forward failed on every port in %1..%2 (%3)")
                         .arg(run->portFirst)
                         .arg(run->portLast)
                         .arg(describe(r)));
            }
        },
        {QStringLiteral("forward"), QStringLiteral("--remove"), local});
}

// FLOW §6.
void ServerDeployer::startServer()
{
    const std::shared_ptr<Run> run = m_run;
    const QStringList args =
        serialArgs({QStringLiteral("shell"), QStringLiteral("CLASSPATH=") + QLatin1String(kDeviceJarPath),
                    QStringLiteral("app_process"), QStringLiteral("/"), QStringLiteral("com.genymobile.scrcpy.Server"),
                    QLatin1String(kServerVersion)})
        + m_options.toServerArgs(run->scid, run->forward);
    emit log(QStringLiteral("$ ") + m_adb->displayCommand(args));
    m_state = State::Connecting;
    m_process = m_adb->startLongRunning(args, this);
    if (m_process->state() == QProcess::NotRunning) {  // a failed start is reported inside start()
        fail(QStringLiteral("could not start the server (%1)").arg(m_process->errorString()));
        return;
    }
    connect(m_process, &QProcess::readyRead, this, &ServerDeployer::onServerReadyRead);
    connect(m_process, &QProcess::finished, this, &ServerDeployer::onServerFinished);
    connect(m_process, &QProcess::errorOccurred, this, [this](QProcess::ProcessError e) {
        if (e == QProcess::FailedToStart && m_state == State::Connecting)
            fail(QStringLiteral("could not start the server (%1)").arg(m_process->errorString()));
    });
    startSocketPhase();
}

// FLOW §7, on a QtConcurrent worker.
void ServerDeployer::startSocketPhase()
{
    const std::shared_ptr<Run> run = m_run;
    {
        std::lock_guard<std::mutex> lock(run->mutex);
        run->workerDone = false;
    }
    emit log(run->forward ? QStringLiteral("connecting to the server through 127.0.0.1:%1").arg(run->port)
                          : QStringLiteral("waiting for the server on 127.0.0.1:%1").arg(run->port));
    QFuture<void> future = QtConcurrent::run([run] { Run::work(run); });
    Q_UNUSED(future);
}

void ServerDeployer::onSocketPhaseDone(const std::shared_ptr<Run>& run)
{
    if (!isCurrent(run, State::Connecting))
        return;
    ServerSockets sockets;
    bool ok = false;
    QString error;
    {
        std::lock_guard<std::mutex> lock(run->mutex);
        ok = run->ok;
        error = run->error;
        if (ok) {
            sockets.video = std::move(run->video);
            sockets.audio = std::move(run->audio);
            sockets.control = std::move(run->control);
        }
    }
    if (!ok) {
        fail(error);
        return;
    }
    run->tunnelOpen = false;  // the worker removed it (FLOW §7c)
    sockets.deviceName = run->deviceName;
    sockets.scid = run->scid;
    sockets.port = run->port;
    sockets.forward = run->forward;
    m_state = State::Connected;
    emit log(QStringLiteral("connected to \"%1\"").arg(sockets.deviceName));
    emit connected(sockets);
}

void ServerDeployer::onServerReadyRead()
{
    if (!m_process)
        return;
    m_partialLine += m_process->readAll();
    qsizetype newline;
    while ((newline = m_partialLine.indexOf('\n')) >= 0) {
        const QByteArray line = m_partialLine.left(newline);
        m_partialLine.remove(0, newline + 1);
        handleServerLine(QString::fromUtf8(line));
    }
}

void ServerDeployer::handleServerLine(const QString& raw)
{
    QString line = raw;
    while (line.endsWith(QLatin1Char('\r')))
        line.chop(1);
    if (line.trimmed().isEmpty())
        return;
    m_lastLines.append(line);
    while (m_lastLines.size() > kKeptOutputLines)
        m_lastLines.removeFirst();
    emit serverOutput(line);
}

void ServerDeployer::onServerFinished(int exitCode, QProcess::ExitStatus status)
{
    onServerReadyRead();
    if (!m_partialLine.isEmpty()) {
        handleServerLine(QString::fromUtf8(m_partialLine));
        m_partialLine.clear();
    }
    const int code = status == QProcess::NormalExit ? exitCode : -1;
    if (m_state == State::Connecting) {
        fail(QStringLiteral("the server exited (code %1) before connecting").arg(code));
    } else if (m_state == State::Connected) {
        m_state = State::Ended;  // start() may run again
        emit log(QStringLiteral("the server exited (code %1)").arg(code));
        emit serverExited(code);
    }
}

void ServerDeployer::fail(const QString& reason)
{
    if (m_state == State::Idle || m_state == State::Failed || m_state == State::Stopped || m_state == State::Ended)
        return;
    QString message = reason;
    if (m_state == State::Connecting && m_process) {
        onServerReadyRead();  // the server's last words usually carry the real reason
        if (!m_lastLines.isEmpty())
            message += QStringLiteral(":\n") + m_lastLines.join(QLatin1Char('\n'));
    }
    m_state = State::Failed;
    releaseRun(false);
    if (m_process) {
        m_process->disconnect(this);
        if (m_process->state() != QProcess::NotRunning)
            m_process->kill();
    }
    emit failed(message);
}

void ServerDeployer::releaseRun(bool waitForWorker)
{
    if (!m_run)
        return;
    const std::shared_ptr<Run> run = std::move(m_run);
    m_run.reset();
    run->requestStop();
    {
        std::unique_lock<std::mutex> lock(run->mutex);
        if (waitForWorker)
            run->cv.wait_for(lock, std::chrono::milliseconds(kWorkerJoinMs), [&run] { return run->workerDone; });
        run->owner = nullptr;  // a worker still running past the bound can no longer reach us
    }
    if (run->tunnelOpen && !run->tunnelClaimed.exchange(true))
        fireAndForget(run->removeTunnelArgs());
    run->tunnelOpen = false;
}

} // namespace sp
