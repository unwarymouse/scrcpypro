#pragma once

#include "sp/SessionOptions.h"
#include "sp/VideoFrame.h"

#include <QMetaType>
#include <QObject>
#include <QSize>
#include <QString>
#include <QTimer>

#include <memory>

namespace sp {

class AdbClient;
class IVideoSurface;
class ServerDeployer;
struct ServerSockets;

// One native mirroring session (one device, one tab): ServerDeployer + the R/D/C/X threads of
// spec §3 "Threads per session" (RENDER §4.1-4.4).
//
//   start() -> Deploying (ServerDeployer) -> Connecting (sockets up, codec meta pending)
//           -> Streaming (first decoded frame) [-> Reconnecting -> Deploying ...] -> Stopping -> Stopped
//
//  R  VideoStreamReader on the video socket (blocking reads)
//  D  decode thread: its event loop is the R->D packet queue (queued `packet` signal, unbounded
//     in v1); Decoder -> FrameMailbox; a GUI wake-up is posted only when push() returns true;
//     stats once per second
//  C  ControlWriter (queue cap 60, droppable/coalesced moves) on the control socket
//  X  DeviceMessageReader on the same control socket (reads only)
//  C and X do not exist in view-only mode.
//
// Lives on the GUI thread; every public function is GUI-thread only. The QThreads are children of
// the session named "R", "D", "C", "X" and are deleted once joined.
//
// Shutdown (stop(), a stream end, the destructor), spec §3: disable input -> shut down the control
// and video sockets -> wait for R, D, C, X to finish (bounded kJoinTimeoutMs; no BlockingQueued
// call exists anywhere, so waiting cannot deadlock) -> drop the mailbox and the workers (closes
// the sockets) -> ServerDeployer::stop() -> Stopped (or Reconnecting).
//
// Reconnect: when the stream ends without stop() (R finished with an error, or the server exited)
// and options.autoReconnect and attempt() < kMaxReconnectAttempts -> Reconnecting, wait
// kReconnectDelayMs, deploy again (attempt() counts up; a failed deploy while reconnecting uses
// the next attempt). attempt() returns to 0 after kStableStreamMs of uninterrupted streaming.
// Otherwise the end is terminal: errorOccurred(reason) then Stopped. A failure of the very first
// deploy is terminal too (the UI offers Retry = start() again).
class ScrcpySession : public QObject
{
    Q_OBJECT

public:
    enum class State { Idle, Deploying, Connecting, Streaming, Reconnecting, Stopping, Stopped };
    Q_ENUM(State)

    struct Stats
    {
        double fps = 0;          // frames decoded per second
        double mbps = 0;         // video socket megabits per second
        int skippedFrames = 0;   // frames overwritten in the mailbox before the GUI took them
        QSize size;              // last decoded frame size
    };

    static constexpr int kMaxReconnectAttempts = 3;
    static constexpr int kReconnectDelayMs = 2000;
    static constexpr int kJoinTimeoutMs = 3000;
    static constexpr int kStatsIntervalMs = 1000;
    static constexpr int kStableStreamMs = 10000;
    static constexpr int kMaxDecodeErrors = 3;   // consecutive failures -> decoder flush + RESET_VIDEO

    ScrcpySession(AdbClient* adb, QString serial, SessionOptions options, QString serverJarPath,
                  QObject* parent = nullptr);
    ~ScrcpySession() override;   // stop() synchronously: joins the threads (bounded), stops the server

    void start();   // from Idle or Stopped; otherwise ignored
    // Idempotent and asynchronous (safe in any state, also while Deploying/Connecting/Reconnecting):
    // emits stateChanged(Stopped) once every thread is joined and the server is stopped.
    void stop();

    // Forwarded to ServerDeployer::setPortRange (tests point it at the fake server's port).
    void setPortRange(int first, int last);

    State state() const;
    QString serial() const;
    QString deviceName() const;
    QSize videoSize() const;        // last decoded frame size (codec meta size before the first frame)
    SessionOptions options() const;
    int attempt() const;            // current reconnect attempt, 0 = none (UI: "(attempt n/3)")

    // GUI thread. attachSurface presents the newest frame immediately (if any). The session keeps
    // decoding while no surface is attached; the newest frame is kept for the next attach.
    void attachSurface(IVideoSurface* surface);
    void detachSurface();

    // Queued to the C thread; dropped when view-only, not connected or stopping.
    void sendControl(const QByteArray& msg, bool droppable = false, quint64 coalesceKey = 0);
    void requestKeyFrame();                              // RESET_VIDEO
    void setDisplayPower(bool on);                       // SET_DISPLAY_POWER
    // SET_CLIPBOARD(sequence 0 = no ack, paste=false; skipped for an empty text) then INJECT_KEYCODE Ctrl+V down/up
    // (RENDER §3.5).
    void sendClipboardAndPaste(const QString& text);

    Stats stats() const;            // the last statsChanged() value (computed over the last second)
    VideoFrame lastFrame() const;   // newest frame taken from the mailbox (invalid before the first)

signals:
    void stateChanged(sp::ScrcpySession::State state);
    void log(const QString& line);   // every adb command, server line, state change, error
    void deviceNameChanged(const QString& name);
    void videoSizeChanged(const QSize& size);
    // Posted (queued) from D when the mailbox goes from empty to full. The session itself calls
    // presentLatest() right after emitting it; receivers may call it too (it is idempotent).
    void frameReady();
    void clipboardReceived(const QString& text);
    void statsChanged(sp::ScrcpySession::Stats stats);
    void errorOccurred(const QString& reason);   // terminal failures (also logged)

public slots:
    // GUI thread: takes the pending frame (if any), keeps it as lastFrame() and presents it on the
    // attached surface.
    void presentLatest();

private:
    struct Pipeline;   // one connection's threads, workers and mailbox (defined in the .cpp)

    void setState(State s);
    void deploy();
    void onConnected(ServerSockets& sockets);
    void onDeployFailed(const QString& reason);
    void onServerExited(int exitCode);
    void onStreamEnded(quint64 generation, bool error, const QString& reason);
    void onThreadFinished(quint64 generation);
    // Ordered asynchronous teardown of the current pipeline; afterTeardown() runs once every
    // thread has finished (or the join timeout expired).
    void beginTeardown();
    // joinMs bounds the final QThread::wait (short on the join-timer path: threads are stuck).
    void finishTeardown(int joinMs);
    void afterTeardown();
    // Joins every thread within joinMs: joined -> delete; still running -> orphan (leak).
    void releasePipeline(int joinMs);
    void scheduleReconnect();
    void endTerminally(const QString& reason);   // errorOccurred + Stopping/teardown + Stopped

    // Posted from D (guarded by the generation: a late post from an old pipeline is ignored).
    void onCodecMeta(quint64 generation, QSize size);
    void onFrameSize(quint64 generation, QSize size);
    void onFrameWake(quint64 generation);
    void onStats(quint64 generation, const Stats& stats);
    void onDecoderFailed(quint64 generation, const QString& reason);

    QString m_serial;
    SessionOptions m_options;
    QString m_jarPath;
    std::unique_ptr<ServerDeployer> m_deployer;

    State m_state = State::Idle;
    bool m_userStopped = false;
    bool m_reconnectAfterTeardown = false;
    int m_attempt = 0;
    quint64 m_generation = 0;

    std::unique_ptr<Pipeline> m_pipeline;
    bool m_tearingDown = false;
    QTimer m_joinTimer;
    QTimer m_reconnectTimer;
    QTimer m_stableTimer;

    QString m_deviceName;
    QSize m_videoSize;
    Stats m_stats;
    VideoFrame m_lastFrame;
    IVideoSurface* m_surface = nullptr;
};

} // namespace sp

Q_DECLARE_METATYPE(sp::ScrcpySession::Stats)
