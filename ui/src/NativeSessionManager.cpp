#include "sp/ui/NativeSessionManager.h"

#include "sp/adb/AdbClient.h"
#include "sp/adb/AdbParse.h"
#include "sp/session/ScrcpySession.h"
#include "sp/ui/FloatingSessionWindow.h"
#include "sp/ui/MainWindow.h"
#include "sp/ui/SessionTab.h"
#include "sp/ui/VideoView.h"
#include "sp/video/Recorder.h"

#include <QGuiApplication>
#include <QScreen>
#include <QTabWidget>
#include <QTimer>

namespace sp::ui {

namespace {

constexpr int kAdbConnectTimeoutMs = 5000;
// Lands before the session's 2 s reconnect delay ends and it deploys again (that deploy's own adb
// calls would otherwise race a still-pending `adb connect`).
constexpr int kAdbReconnectTimeoutMs = 1500;

// Force Wireless.
constexpr int kWirelessPort = 5555;
constexpr int kReadAddressTimeoutMs = 5000;
constexpr int kTcpipTimeoutMs = 10000;
constexpr int kWirelessConnectTimeoutMs = 5000;
constexpr int kWirelessConnectTries = 3;
constexpr int kWirelessConnectDelayMs = 1500;   // before each try: adbd restarts in TCP mode after `adb tcpip`

QString resultText(const AdbResult& r, int timeoutMs)
{
    if (r.failedToStart)
        return QStringLiteral("adb failed to start");
    if (r.timedOut)
        return QStringLiteral("timed out after %1 s").arg(timeoutMs / 1000.0);   // "1.5", "5"
    return r.combined();
}

} // namespace

// A Force Wireless switch in flight (see the header).
struct NativeSessionManager::WirelessSwitch {
    QPointer<AdbClient> adb;
    QString usbSerial;
    QColor color;
    quint64 token = 0;
    QString endpoint;   // <ip>:5555 once the address is known
    int connectTries = 0;
    std::function<void(const QString&)> done;
};

struct NativeSessionManager::Entry {
    QString serial;
    QColor color;
    quint64 token = 0;             // tells this entry from a later one on the same serial
    QPointer<AdbClient> adb;
    std::unique_ptr<ScrcpySession> session;
    QPointer<SessionTab> tab;      // a tab page, or a floating window's central widget; deleted by remove()
    QPointer<FloatingSessionWindow> floating;   // the tab's window while detached; deleted by remove() / dock()
    QString title;                 // the tab's title (re-dock)
    QString recordPath;            // recorded from the first packet ("" = no recording asked for)
    bool recordPending = false;    // startRecording() before each start until the session streamed once
    bool userStopped = false;
    bool streamedOnce = false;
    bool removalQueued = false;
    bool retryPending = false;     // a Retry waits for its `adb connect`
};

NativeSessionManager::NativeSessionManager(MainWindow* window, Fonts* fonts, QObject* parent)
    : QObject(parent)
    , m_window(window)
    , m_fonts(fonts)
{
    connect(m_window, &MainWindow::fullscreenToggled, this, &NativeSessionManager::syncFullscreen);
    // Switching tabs shows that tab's status (a background tab's changes only move its dot).
    connect(m_window->tabs(), &QTabWidget::currentChanged, this, [this](int index) {
        auto* tab = qobject_cast<SessionTab*>(m_window->tabs()->widget(index));
        if (tab && !serialOfTab(tab).isEmpty())
            m_window->setStatus(tab->statusText(), tab->statusColor());
    });
    connect(m_window, &MainWindow::detachRequested, this, [this](int index) {
        const QString serial = serialOfTab(m_window->tabs()->widget(index));
        if (!serial.isEmpty())
            detach(serial);
    });
}

NativeSessionManager::~NativeSessionManager()
{
    for (auto& [serial, e] : m_entries) {
        disconnect(e->session.get(), nullptr, this, nullptr);
        delete e->tab;          // detaches the view first
        delete e->floating;     // empty by now
        e->session.reset();     // a live session stops synchronously (bounded join)
    }
    m_entries.clear();
}

void NativeSessionManager::setPortRange(int first, int last)
{
    m_portFirst = first;
    m_portLast = last;
}

void NativeSessionManager::setScreenshotDir(const QString& dir)
{
    m_screenshotDir = dir;
    for (auto& [serial, e] : m_entries)
        if (e->tab)
            e->tab->setScreenshotDir(dir);
}

void NativeSessionManager::setRecordDir(const QString& dir)
{
    m_recordDir = dir;
    for (auto& [serial, e] : m_entries)
        if (e->tab)
            e->tab->setRecordDir(dir);
}

void NativeSessionManager::setRecordPathPicker(std::function<QString(const QString& suggested)> picker)
{
    m_recordPicker = std::move(picker);
    for (auto& [serial, e] : m_entries)
        if (e->tab)
            e->tab->setRecordPathPicker(m_recordPicker);
}

void NativeSessionManager::setShowStats(bool on)
{
    m_showStats = on;
}

NativeSessionManager::Entry* NativeSessionManager::entry(const QString& serial) const
{
    const auto it = m_entries.find(serial);
    return it != m_entries.end() ? it->second.get() : nullptr;
}

bool NativeSessionManager::has(const QString& serial) const
{
    return entry(serial) != nullptr;
}

int NativeSessionManager::count() const
{
    return int(m_entries.size());
}

QStringList NativeSessionManager::serials() const
{
    QStringList out;
    for (const auto& [serial, e] : m_entries)
        out << serial;
    return out;
}

QColor NativeSessionManager::color(const QString& serial) const
{
    const Entry* e = entry(serial);
    return e ? e->color : QColor();
}

bool NativeSessionManager::isStreaming(const QString& serial) const
{
    const Entry* e = entry(serial);
    return e && e->session->state() == ScrcpySession::State::Streaming;
}

ScrcpySession* NativeSessionManager::session(const QString& serial) const
{
    const Entry* e = entry(serial);
    return e ? e->session.get() : nullptr;
}

SessionTab* NativeSessionManager::tab(const QString& serial) const
{
    const Entry* e = entry(serial);
    return e ? e->tab.data() : nullptr;
}

QString NativeSessionManager::serialOfTab(const QWidget* page) const
{
    if (!page)
        return {};
    for (const auto& [serial, e] : m_entries)
        if (e->tab == page)
            return serial;
    return {};
}

bool NativeSessionManager::open(AdbClient* adb, const QString& serial, const SessionOptions& options,
                                const QString& serverJarPath, const QString& title, const QColor& color,
                                const QString& recordPath)
{
    if (serverJarPath.isEmpty()) {
        emit log(QStringLiteral("ERROR: scrcpy-server is not bundled next to the app, so in-app tabs cannot start — "
                                "use \"Connect in external window\" instead."),
                 {}, {});
        return false;
    }
    if (has(serial)) {
        emit log(QStringLiteral("Already connected to %1.").arg(serial), {}, {});
        return false;
    }

    auto owned = std::make_unique<Entry>();
    Entry* e = owned.get();
    e->serial = serial;
    e->color = color;
    e->token = m_nextToken++;
    e->adb = adb;
    e->recordPath = recordPath;
    e->recordPending = !recordPath.isEmpty();
    e->title = title;
    e->session = std::make_unique<ScrcpySession>(adb, serial, options, serverJarPath);
    if (m_portFirst > 0)
        e->session->setPortRange(m_portFirst, m_portLast);
    ScrcpySession* session = e->session.get();
    connect(session, &ScrcpySession::log, this, [this, serial, color](const QString& line) { emit log(line, serial, color); });
    connect(session, &ScrcpySession::stateChanged, this, [this, serial] { onStateChanged(serial); });

    auto* tab = new SessionTab(session, m_fonts);
    e->tab = tab;
    tab->setWindowTitle(title);   // the floating window's "<title> — scrcpy pro"
    tab->setSessionColor(color);
    tab->setScreenshotDir(m_screenshotDir);
    tab->setRecordDir(m_recordDir);
    tab->setRecordPathPicker(m_recordPicker);
    tab->setShowStats(m_showStats);
    connect(tab, &SessionTab::statsToggled, this, [this](bool on) {
        m_showStats = on;
        emit showStatsChanged(on);
    });
    connect(tab, &SessionTab::log, this, [this, serial, color](const QString& line) { emit log(line, serial, color); });
    connect(tab, &SessionTab::closeRequested, this, [this, serial] { stop(serial); });
    tab->setRetryHandler([this, serial] { retry(serial); });
    connect(tab, &SessionTab::fullscreenRequested, this, [this, tab](bool on) {
        if (!tab->isFloating())   // a floating tab's window handles it
            m_window->setFullscreenMode(on);
    });
    connect(tab, &SessionTab::detachRequested, this, [this, serial] { detach(serial); });
    connect(tab, &SessionTab::statusChanged, this, [this, tab](const QString& text, const QColor& dot) {
        m_window->setSessionTabDot(tab, dot);
        if (m_window->tabs()->currentWidget() == tab)   // the status bar shows the current tab only
            m_window->setStatus(text, dot);
    });
    m_entries[serial] = std::move(owned);

    m_window->addSessionTab(tab, title, color);
    tab->setFullscreen(m_window->isFullscreenMode());
    tab->view()->setFocus(Qt::OtherFocusReason);
    emit changed();

    if (!SessionOptions::isWirelessSerial(serial)) {
        startSession(serial);
        return true;
    }
    // A typed ip:port may not be an adb device yet (Detect only connects remembered endpoints).
    adbConnect(serial, kAdbConnectTimeoutMs, [this, serial] {
        Entry* e = entry(serial);
        if (e->userStopped)
            remove(serial);
        else
            startSession(serial);
    });
    return true;
}

// `adb connect <serial>` (logged), then `then` if the entry is still the same one. Wireless only.
// False (and `then` never runs) when there is no such entry or its AdbClient is gone.
bool NativeSessionManager::adbConnect(const QString& serial, int timeoutMs, std::function<void()> then)
{
    Entry* e = entry(serial);
    if (!e || !e->adb)
        return false;
    QPointer<NativeSessionManager> self(this);
    const quint64 token = e->token;
    const QColor color = e->color;
    e->adb->run({QStringLiteral("connect"), serial}, timeoutMs,
                [self, serial, token, color, timeoutMs, then = std::move(then)](const AdbResult& r) {
        if (!self)
            return;
        const Entry* e = self->entry(serial);
        if (!e || e->token != token)
            return;
        const QString out = resultText(r, timeoutMs);
        emit self->log(QStringLiteral("adb connect %1 → %2").arg(serial, out.isEmpty() ? QStringLiteral("no output") : out),
                       serial, color);
        if (then)
            then();
    });
    return true;
}

// ── Force Wireless ───────────────────────────────────────────────────────────

void NativeSessionManager::switchToWireless(AdbClient* adb, const QString& usbSerial, const QColor& color,
                                            std::function<void(const QString& endpoint)> done)
{
    if (!adb || isSwitching(usbSerial))
        return;
    auto s = std::make_unique<WirelessSwitch>();
    s->adb = adb;
    s->usbSerial = usbSerial;
    s->color = color;
    s->token = m_nextToken++;
    s->done = std::move(done);
    m_switches[usbSerial] = std::move(s);
    emit log(QStringLiteral("Force Wireless: switching %1 from USB to Wi-Fi (adb tcpip %2)…").arg(usbSerial).arg(kWirelessPort),
             usbSerial, color);
    switchReadAddress(usbSerial, false);
}

bool NativeSessionManager::isSwitching(const QString& usbSerial) const
{
    return m_switches.count(usbSerial) > 0;
}

NativeSessionManager::WirelessSwitch* NativeSessionManager::wirelessSwitch(const QString& usbSerial, quint64 token) const
{
    const auto it = m_switches.find(usbSerial);
    return it != m_switches.end() && it->second->token == token ? it->second.get() : nullptr;
}

// One adb step of a switch: `next` runs with its result while the switch is still the same one.
void NativeSessionManager::switchRun(const QString& usbSerial, const QStringList& args, int timeoutMs, SwitchStep next)
{
    const auto it = m_switches.find(usbSerial);
    if (it == m_switches.end())
        return;
    WirelessSwitch* s = it->second.get();
    if (!s->adb) {
        switchFinish(usbSerial, QStringLiteral("adb"));
        return;
    }
    QPointer<NativeSessionManager> self(this);
    const quint64 token = s->token;
    s->adb->run(args, timeoutMs, [self, usbSerial, token, timeoutMs, next = std::move(next)](const AdbResult& r) {
        if (!self)
            return;
        if (WirelessSwitch* s = self->wirelessSwitch(usbSerial, token))
            next(*s, r, resultText(r, timeoutMs));
    });
}

void NativeSessionManager::switchLog(const WirelessSwitch& s, const QStringList& args, const QString& result)
{
    const QString cmd = s.adb ? s.adb->displayCommand(args) : QStringLiteral("adb ") + args.join(QLatin1Char(' '));
    emit log(QStringLiteral("Force Wireless: %1 → %2").arg(cmd, result.isEmpty() ? QStringLiteral("no output") : result),
             s.usbSerial, s.color);
}

// The Wi-Fi address first: `ip -f inet addr show wlan0`, else the src of a wlan route.
void NativeSessionManager::switchReadAddress(const QString& usbSerial, bool viaRoute)
{
    const QStringList args = viaRoute
        ? QStringList{QStringLiteral("-s"), usbSerial, QStringLiteral("shell"), QStringLiteral("ip"), QStringLiteral("route")}
        : QStringList{QStringLiteral("-s"), usbSerial, QStringLiteral("shell"), QStringLiteral("ip"), QStringLiteral("-f"),
                      QStringLiteral("inet"), QStringLiteral("addr"), QStringLiteral("show"), QStringLiteral("wlan0")};
    switchRun(usbSerial, args, kReadAddressTimeoutMs, [this, usbSerial, args, viaRoute](WirelessSwitch& s, const AdbResult& r, const QString& out) {
        const QString ip = r.ok() ? adbparse::parseWlanIp(r.stdOut) : QString();
        if (ip.isEmpty()) {
            const QString why = r.ok() || out.isEmpty() ? QString() : QStringLiteral(" (%1)").arg(out.section(QLatin1Char('\n'), 0, 0));
            switchLog(s, args, QStringLiteral("no Wi-Fi address") + why);
            if (viaRoute)
                switchFinish(usbSerial, QStringLiteral("reading the Wi-Fi address"));
            else
                switchReadAddress(usbSerial, true);
            return;
        }
        switchLog(s, args, ip);
        s.endpoint = QStringLiteral("%1:%2").arg(ip).arg(kWirelessPort);
        switchTcpip(usbSerial);
    });
}

void NativeSessionManager::switchTcpip(const QString& usbSerial)
{
    const QStringList args{QStringLiteral("-s"), usbSerial, QStringLiteral("tcpip"), QString::number(kWirelessPort)};
    switchRun(usbSerial, args, kTcpipTimeoutMs, [this, usbSerial, args](WirelessSwitch& s, const AdbResult& r, const QString& out) {
        switchLog(s, args, out);
        if (!r.ok()) {
            switchFinish(usbSerial, QStringLiteral("adb tcpip %1").arg(kWirelessPort));
            return;
        }
        switchConnectLater(usbSerial);
    });
}

void NativeSessionManager::switchConnectLater(const QString& usbSerial)
{
    const auto it = m_switches.find(usbSerial);
    if (it == m_switches.end())
        return;
    const quint64 token = it->second->token;
    QTimer::singleShot(kWirelessConnectDelayMs, this, [this, usbSerial, token] {
        if (wirelessSwitch(usbSerial, token))
            switchConnect(usbSerial);
    });
}

void NativeSessionManager::switchConnect(const QString& usbSerial)
{
    const auto it = m_switches.find(usbSerial);
    if (it == m_switches.end())
        return;
    ++it->second->connectTries;
    const QStringList args{QStringLiteral("connect"), it->second->endpoint};
    switchRun(usbSerial, args, kWirelessConnectTimeoutMs, [this, usbSerial, args](WirelessSwitch& s, const AdbResult& r, const QString& out) {
        switchLog(s, args, out);
        if (!r.timedOut && !r.failedToStart && adbparse::connectSucceeded(out))
            switchFinish(usbSerial, {});
        else if (s.connectTries < kWirelessConnectTries)
            switchConnectLater(usbSerial);
        else
            switchFinish(usbSerial, QStringLiteral("adb connect %1").arg(s.endpoint));
    });
}

// Ends the switch: done(endpoint), or a WARNING and done("") after a failed step.
void NativeSessionManager::switchFinish(const QString& usbSerial, const QString& failedStep)
{
    const auto it = m_switches.find(usbSerial);
    if (it == m_switches.end())
        return;
    std::unique_ptr<WirelessSwitch> s = std::move(it->second);
    m_switches.erase(it);
    QString endpoint = s->endpoint;
    if (!failedStep.isEmpty()) {
        emit log(QStringLiteral("WARNING: Force Wireless: %1 failed — mirroring over USB").arg(failedStep), usbSerial, s->color);
        endpoint.clear();
    }
    if (s->done)
        s->done(endpoint);
}

void NativeSessionManager::startSession(const QString& serial)
{
    if (Entry* e = entry(serial)) {
        startPendingRecording(e);
        e->session->start();
    }
}

// The connect-time recording starts while Idle, so the first connection's file begins at packet 0.
// Until the session has streamed once a Retry starts it again (a failed first deploy ended it).
void NativeSessionManager::startPendingRecording(Entry* e)
{
    if (e->recordPending && !e->session->isRecording())
        e->session->startRecording(e->recordPath, Recorder::containerForPath(e->recordPath));
}

void NativeSessionManager::onStateChanged(const QString& serial)
{
    Entry* e = entry(serial);
    if (!e)
        return;
    const ScrcpySession::State state = e->session->state();
    if (state == ScrcpySession::State::Streaming && !e->streamedOnce) {
        e->streamedOnce = true;
        e->recordPending = false;
        emit firstStreaming(serial);
    } else if (state == ScrcpySession::State::Reconnecting && SessionOptions::isWirelessSerial(serial)) {
        // Like the external path's every attempt: the adb transport of a Wi-Fi device may be gone
        // too. The session deploys again after its 2 s delay, which covers this call.
        adbConnect(serial, kAdbReconnectTimeoutMs, {});
    } else if (state == ScrcpySession::State::Stopped && e->userStopped && !e->removalQueued) {
        e->removalQueued = true;   // not inside the session's own signal
        QTimer::singleShot(0, this, [this, serial] { remove(serial); });
    }
    // The device row follows: connected while it runs, not connected once it ended in an error.
    if (state == ScrcpySession::State::Streaming || (state == ScrcpySession::State::Stopped && !e->userStopped))
        emit changed();
}

void NativeSessionManager::stop(const QString& serial)
{
    Entry* e = entry(serial);
    if (!e)
        return;
    e->userStopped = true;
    const ScrcpySession::State state = e->session->state();
    if (state == ScrcpySession::State::Idle || state == ScrcpySession::State::Stopped) {
        // Not started yet (adb connect pending) or already ended in an error: nothing to wait for.
        if (!e->removalQueued) {
            e->removalQueued = true;
            QTimer::singleShot(0, this, [this, serial] { remove(serial); });
        }
        return;
    }
    e->session->stop();   // asynchronous: Stopped removes the tab
}

void NativeSessionManager::stopAll()
{
    m_switches.clear();   // their pending adb calls and timers find nothing; `done` never runs
    for (const QString& serial : serials())
        stop(serial);
    for (auto& [serial, e] : m_entries)   // closed, not re-docked; remove() deletes them
        if (e->floating)
            e->floating->hide();
}

void NativeSessionManager::retry(const QString& serial)
{
    Entry* e = entry(serial);
    if (!e)
        return;
    if (e->floating) {
        e->floating->raise();
        e->floating->activateWindow();
    } else if (e->tab) {
        m_window->tabs()->setCurrentWidget(e->tab);
    }
    if (e->session->state() != ScrcpySession::State::Stopped || e->userStopped || e->retryPending)
        return;
    if (!SessionOptions::isWirelessSerial(serial)) {
        e->session->start();
        startPendingRecording(e);   // after start(): a Stopped session refuses to record
        return;
    }
    e->retryPending = true;
    const bool started = adbConnect(serial, kAdbReconnectTimeoutMs, [this, serial] {
        Entry* e = entry(serial);
        e->retryPending = false;
        if (!e->userStopped && e->session->state() == ScrcpySession::State::Stopped) {
            e->session->start();
            startPendingRecording(e);
        }
    });
    if (!started)
        e->retryPending = false;   // no `adb connect` (AdbClient gone): nothing will clear it later
}

void NativeSessionManager::remove(const QString& serial)
{
    const auto it = m_entries.find(serial);
    if (it == m_entries.end())
        return;
    std::unique_ptr<Entry> e = std::move(it->second);
    m_entries.erase(it);
    disconnect(e->session.get(), nullptr, this, nullptr);
    if (e->tab) {
        QTabWidget* tabs = m_window->tabs();
        const int index = tabs->indexOf(e->tab);
        if (index >= 0)
            tabs->removeTab(index);
        delete e->tab;
    }
    delete e->floating;   // after its tab (its central widget)
    e->session.reset();
    emit ended(serial);
    emit changed();
}

void NativeSessionManager::syncFullscreen()
{
    const bool on = m_window->isFullscreenMode();
    for (auto& [serial, e] : m_entries)
        if (e->tab && !e->floating)
            e->tab->setFullscreen(on);
}

void NativeSessionManager::detach(const QString& serial)
{
    Entry* e = entry(serial);
    if (!e || !e->tab || e->floating)
        return;
    SessionTab* tab = e->tab;
    if (tab->isFullscreen())
        tab->setFullscreen(false);   // the main window leaves full screen with it
    const bool shown = tab->isVisible();
    const QPoint at = tab->mapToGlobal(QPoint(0, 0));
    QTabWidget* tabs = m_window->tabs();
    const int index = tabs->indexOf(tab);
    if (index > 0)
        tabs->removeTab(index);   // the page only; the widget moves on
    auto* window = new FloatingSessionWindow(tab);   // reparents it: same tab, view and session
    e->floating = window;
    tab->setFloating(true);
    connect(window, &FloatingSessionWindow::dockRequested, this, [this, serial] { dock(serial); });
    // Where the video was, kept on that screen.
    const QPoint topLeft = shown ? at : m_window->frameGeometry().topLeft() + QPoint(40, 40);
    QScreen* screen = QGuiApplication::screenAt(topLeft);
    if (!screen)
        screen = m_window->screen();
    window->showAt(topLeft, screen ? screen->availableGeometry() : QRect());
    window->raise();
    window->activateWindow();
    tab->view()->setFocus(Qt::OtherFocusReason);
}

void NativeSessionManager::dock(const QString& serial)
{
    Entry* e = entry(serial);
    if (!e || !e->floating)
        return;
    FloatingSessionWindow* window = e->floating;
    e->floating = nullptr;
    disconnect(window, nullptr, this, nullptr);
    SessionTab* tab = window->takeTab();   // out of full screen, parentless
    window->hide();
    window->deleteLater();   // dockRequested may come from inside its closeEvent
    if (!tab)
        return;
    tab->setFloating(false);
    m_window->insertSessionTab(1, tab, e->title, tab->statusColor());
    tab->setFullscreen(m_window->isFullscreenMode());
    if (!m_window->isVisible() || m_window->isMinimized())
        m_window->showNormal();   // hidden in the tray or minimised: the mirror must not vanish
    m_window->raise();
    m_window->activateWindow();
    tab->view()->setFocus(Qt::OtherFocusReason);
}

} // namespace sp::ui
