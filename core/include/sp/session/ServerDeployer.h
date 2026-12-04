#pragma once

#include "sp/SessionOptions.h"
#include "sp/net/Socket.h"

#include <QObject>
#include <QPointer>
#include <QProcess>
#include <QString>
#include <QStringList>

#include <functional>
#include <memory>

namespace sp {

class AdbClient;
struct AdbResult;

// What ServerDeployer hands over: the sockets positioned right after the 64-byte device name
// (the next bytes on `video` are the 12-byte codec meta, on `audio` the 4-byte codec id).
// `audio` is closed unless options.audio; `control` is closed for view-only.
struct ServerSockets
{
    net::Socket video;
    net::Socket audio;
    net::Socket control;
    QString deviceName;
    quint32 scid = 0;
    int port = 0;
    bool forward = false;
};

// Gets a stock scrcpy-server 3.3.4 running on one device and returns its connected sockets
// (FLOW = docs/research/scrcpy-client-flow.md §4-§7, PROTO = scrcpy-protocol-3.3.4.md §A-§B):
//
//   push jar -> tunnel (reverse + listen on 27183..27199, else forward) -> `adb shell ...
//   app_process` -> worker: accept (reverse) / connect + dummy byte (forward) video, then audio (if
//   asked for), then control -> TCP_NODELAY on control -> remove the tunnel -> read the 64-byte name -> connected().
//
// Lives on the GUI thread. Only the blocking socket phase runs on a QtConcurrent worker; its
// result comes back through a queued call. Exactly one of connected()/failed() per start(),
// unless stop() comes first (after stop() only log() may still fire). start() again after
// failed(), serverExited() or stop() for a fresh attempt (new scid, re-push). While connecting,
// failed() quotes the server's last output lines.
//
// The reverse tunnel's port walk also falls back to forward when no port in the range can be
// bound (stock adb_tunnel.c behaviour), not only when `adb reverse` itself fails.
//
// connected() carries a move-only value by non-const reference (moc's generated invoker copies
// by-value arguments, which a move-only type cannot satisfy): connect it DIRECTLY (same thread, the
// default here) to a slot or lambda taking `sp::ServerSockets&` and std::move from it. Exactly one
// receiver may take it; a queued connection cannot carry it.
class ServerDeployer : public QObject
{
    Q_OBJECT

public:
    static constexpr int kPushTimeoutMs = 30000;     // adb push
    static constexpr int kAdbTimeoutMs = 5000;       // every other adb command
    static constexpr int kSocketDeadlineMs = 15000;  // whole accept/connect phase (ours; stock has none)
    static constexpr int kDeviceNameTimeoutMs = 10000;
    static constexpr int kStopGraceMs = 1000;        // FLOW §10 step 4 (WATCHDOG_DELAY)
    static constexpr int kWorkerJoinMs = 3000;       // stop(): bounded wait for the socket worker
    static constexpr int kKeptOutputLines = 10;      // server output quoted in failed()
    static constexpr const char* kDeviceJarPath = "/data/local/tmp/scrcpy-server.jar";

    ServerDeployer(AdbClient* adb, QString serial, QString serverJarPath, QObject* parent = nullptr);
    ~ServerDeployer() override;  // stop()

    // Local port range for the tunnel; default proto::kPortFirst..kPortLast. Takes effect at the
    // next start() (tests point it at free ports).
    void setPortRange(int first, int last);

    void start(const SessionOptions& options);  // async; FLOW §4-§7 in order; emits connected() or failed()
    // Idempotent and safe in any state (also before start()). Wakes and waits (bounded) for the
    // socket worker, gives the adb shell process 1 s to exit, then kills it, and removes the tunnel
    // if it is still registered. Emits no connected/failed/serverExited. After connected(), close
    // the handed-over sockets first so the server can exit within the grace period.
    void stop();
    QProcess* serverProcess() const;  // the `adb shell ... app_process` process (nullptr before start)

signals:
    void log(const QString& line);            // "$ adb ..." commands and progress
    void serverOutput(const QString& line);   // each line of the server's stdout/stderr
    void connected(sp::ServerSockets& sockets);  // emitted on the GUI thread; receiver takes ownership (std::move)
    void failed(const QString& reason);
    void serverExited(int exitCode);          // after connected(): the adb shell process ended (= session over)

private:
    enum class State { Idle, Pushing, Tunneling, Connecting, Connected, Ended, Failed, Stopped };  // Ended: server exited after connected()
    struct Run;  // one start()'s shared state with the socket worker (defined in the .cpp)

    QStringList serialArgs(const QStringList& args) const;
    // `args` without "-s <serial>". `done` runs only while `expected` is still the current state of
    // the same start(); otherwise a successful command is undone with `undoArgs` (if any).
    void runAdb(const QStringList& args, State expected, std::function<void(const AdbResult&)> done,
                const QStringList& undoArgs = {});
    void fireAndForget(const QStringList& fullArgs);
    bool isCurrent(const std::shared_ptr<Run>& run, State expected) const;

    void push();
    void tryReverse(int port);
    void tryForward(int port);
    void startServer();
    void startSocketPhase();
    void onSocketPhaseDone(const std::shared_ptr<Run>& run);
    void onServerReadyRead();
    void onServerFinished(int exitCode, QProcess::ExitStatus status);
    void handleServerLine(const QString& line);

    void fail(const QString& reason);
    // Wakes the worker, optionally waits for it (bounded), detaches it from this object and
    // removes the tunnel if it is still registered.
    void releaseRun(bool waitForWorker);

    QPointer<AdbClient> m_adb;
    QString m_serial;
    QString m_jarPath;
    int m_portFirst;
    int m_portLast;

    State m_state = State::Idle;
    SessionOptions m_options;
    std::shared_ptr<Run> m_run;
    QProcess* m_process = nullptr;
    QByteArray m_partialLine;
    QStringList m_lastLines;
};

} // namespace sp
