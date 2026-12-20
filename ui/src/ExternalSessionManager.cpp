#include "sp/ui/ExternalSessionManager.h"

#include "sp/adb/AdbClient.h"
#include "sp/adb/AdbParse.h"
#include "sp/session/ExternalSession.h"
#include "sp/ui/AdbTasks.h"
#include "sp/ui/AppPaths.h"
#include "sp/video/Recorder.h"

#include <QPointer>
#include <QTimer>

#include <utility>
#include <vector>

namespace sp::ui {

namespace {

constexpr int kAdbConnectTimeoutMs = 5000;
constexpr int kMaxReconnects = 3;
constexpr int kReconnectDelayMs = 2000;

} // namespace

struct ExternalSessionManager::Session {
    QString serial, ip;
    QColor color;
    SessionOptions options;
    QString recordBase;           // chosen recording file, "" = not recording
    bool wireless = false;
    bool autoReconnect = false;
    bool userStopped = false;
    int attempt = 0;
    quint64 token = 0;            // tells this session from a later one on the same serial
    QPointer<ExternalSession> proc;
};

ExternalSessionManager::ExternalSessionManager(std::function<Environment()> environment, QObject* parent)
    : QObject(parent)
    , m_environment(std::move(environment))
{
}

ExternalSessionManager::~ExternalSessionManager()
{
    for (auto& [serial, s] : m_sessions) {
        if (s->proc) {
            disconnect(s->proc, nullptr, this, nullptr);
            delete s->proc;   // kills a still-running scrcpy
        }
    }
    m_sessions.clear();
}

void ExternalSessionManager::setPrefixArgs(const QStringList& prefixArgs)
{
    m_prefixArgs = prefixArgs;
}

bool ExternalSessionManager::has(const QString& serial) const
{
    return m_sessions.count(serial) > 0;
}

int ExternalSessionManager::count() const
{
    return int(m_sessions.size());
}

QColor ExternalSessionManager::color(const QString& serial) const
{
    const auto it = m_sessions.find(serial);
    return it != m_sessions.end() ? it->second->color : QColor();
}

QString ExternalSessionManager::ip(const QString& serial) const
{
    const auto it = m_sessions.find(serial);
    return it != m_sessions.end() ? it->second->ip : QString();
}

QString ExternalSessionManager::firstIp() const
{
    return m_sessions.empty() ? QString() : m_sessions.begin()->second->ip;
}

void ExternalSessionManager::add(const QString& serial, const SessionOptions& options, const QString& recordBase,
                                 const QColor& color)
{
    auto session = std::make_unique<Session>();
    session->serial = serial;
    session->wireless = SessionOptions::isWirelessSerial(serial);
    session->ip = session->wireless ? serial.section(QLatin1Char(':'), 0, 0) : serial;
    session->color = color;
    session->options = options;
    session->recordBase = recordBase;
    session->autoReconnect = options.autoReconnect && session->wireless;
    session->token = m_nextToken++;
    m_sessions[serial] = std::move(session);
}

void ExternalSessionManager::launch(const QString& serial)
{
    const auto it = m_sessions.find(serial);
    if (it != m_sessions.end())
        launch(serial, it->second->token);
}

ExternalSessionManager::Session* ExternalSessionManager::liveSession(const QString& serial, quint64 token)
{
    const auto it = m_sessions.find(serial);
    return it != m_sessions.end() && it->second->token == token ? it->second.get() : nullptr;
}

// One attempt: (re)establish the adb connection of a wireless device, then start scrcpy.
void ExternalSessionManager::launch(const QString& serial, quint64 token)
{
    Session* s = liveSession(serial, token);
    if (!s)
        return;
    if (s->userStopped) {
        endSession(serial);
        return;
    }
    if (!s->wireless) {
        startProcess(s);
        return;
    }
    QPointer<ExternalSessionManager> self(this);
    m_environment().adb->run({QStringLiteral("connect"), serial}, kAdbConnectTimeoutMs,
                             [self, serial, token](const AdbResult& r) {
        if (!self)
            return;
        Session* s = self->liveSession(serial, token);
        if (!s)
            return;
        const QString out = adbResultText(r, kAdbConnectTimeoutMs);
        emit self->log(QStringLiteral("adb connect %1 → %2").arg(serial, out.isEmpty() ? QStringLiteral("no output") : out),
                       serial, s->color);
        if (s->userStopped)
            self->endSession(serial);
        else
            self->startProcess(s);
    });
}

void ExternalSessionManager::startProcess(Session* s)
{
    SessionOptions options = s->options;
    options.recordEnabled = !s->recordBase.isEmpty();
    options.recordPath = Recorder::pathForAttempt(s->recordBase, s->attempt);
    if (options.recordEnabled && s->attempt > 0)
        emit log(QStringLiteral("Recording (reconnect #%1) → %2").arg(s->attempt).arg(paths::native(options.recordPath)),
                 s->serial, s->color);

    const Environment env = m_environment();
    // Force Wireless switches a USB device; an mDNS serial (adb-…._adb-tls-connect._tcp) is on
    // Wi-Fi already and must not get --tcpip (scrcpy would restart its adbd in TCP mode).
    adbparse::DeviceEntry entry;
    entry.serial = s->serial;
    const bool forceWireless = env.forceWireless && !entry.isWireless();
    auto* proc = new ExternalSession(env.scrcpyPath, s->serial, options, forceWireless, this);
    proc->setPrefixArgs(m_prefixArgs);
    proc->setAdbPath(env.adbPath);
    const QString serial = s->serial;
    const quint64 token = s->token;
    const QColor color = s->color;
    connect(proc, &ExternalSession::log, this, [this, serial, color](const QString& line) { emit log(line, serial, color); });
    connect(proc, &ExternalSession::started, this, [this, serial, token] { onStarted(serial, token); });
    connect(proc, &ExternalSession::exited, this,
            [this, serial, token](int code, bool failedToStart) { onExited(serial, token, code, failedToStart); });
    s->proc = proc;
    proc->start();   // a failed start may report back (and end the session) before this returns
}

void ExternalSessionManager::onStarted(const QString& serial, quint64 token)
{
    Session* s = liveSession(serial, token);
    if (!s)
        return;
    const bool reconnected = s->attempt > 0;
    if (reconnected)
        emit log(QStringLiteral("Reconnected."), serial, s->color);
    emit started(serial, reconnected);
}

void ExternalSessionManager::onExited(const QString& serial, quint64 token, int code, bool failedToStart)
{
    Session* s = liveSession(serial, token);
    if (!s)
        return;
    if (s->proc) {
        s->proc->deleteLater();   // we are inside its signal
        s->proc.clear();
    }
    if (failedToStart) {
        emit log(QStringLiteral("ERROR: '%1' could not be started. Is scrcpy installed and on PATH, or is its path set in "
                                "Settings?").arg(m_environment().scrcpyPath), serial, s->color);
        endSession(serial);
        return;
    }
    emit log(QStringLiteral("scrcpy exited (code %1)").arg(code), serial, s->color);
    if (s->userStopped || code == 0 || !s->autoReconnect) {
        endSession(serial);
        return;
    }
    if (s->attempt >= kMaxReconnects) {
        emit log(QStringLiteral("Auto-reconnect: gave up after %1 attempt(s).").arg(kMaxReconnects), serial, s->color);
        endSession(serial);
        return;
    }
    ++s->attempt;
    emit reconnecting(serial);
    emit log(QStringLiteral("Connection dropped — reconnecting (attempt %1/%2)…").arg(s->attempt).arg(kMaxReconnects),
             serial, s->color);
    QTimer::singleShot(kReconnectDelayMs, this, [this, serial, token] { launch(serial, token); });
}

void ExternalSessionManager::stop(const QString& serial)
{
    const auto it = m_sessions.find(serial);
    if (it == m_sessions.end())
        return;
    Session* s = it->second.get();
    s->userStopped = true;
    if (s->proc && s->proc->isRunning())
        s->proc->stop();        // graceful; exited() then ends the session
    else if (!s->proc)
        endSession(serial);     // between attempts: nothing to wait for
}

void ExternalSessionManager::stopAll()
{
    std::vector<QString> idle;
    for (auto& [serial, s] : m_sessions) {
        s->userStopped = true;   // no reconnect on the way out
        if (s->proc && s->proc->isRunning())
            s->proc->stop();     // graceful first, so a recording is finalised
        else
            idle.push_back(serial);
    }
    for (const QString& serial : idle)
        endSession(serial);
}

void ExternalSessionManager::endSession(const QString& serial)
{
    const auto it = m_sessions.find(serial);
    if (it == m_sessions.end())
        return;
    const QString ip = it->second->ip;
    if (ExternalSession* proc = it->second->proc) {
        disconnect(proc, nullptr, this, nullptr);
        proc->deleteLater();
    }
    m_sessions.erase(it);
    emit ended(ip);
}

} // namespace sp::ui
