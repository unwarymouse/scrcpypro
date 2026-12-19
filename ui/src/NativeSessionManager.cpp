#include "sp/ui/NativeSessionManager.h"

#include "sp/adb/AdbClient.h"
#include "sp/adb/AdbParse.h"
#include "sp/session/ScrcpySession.h"
#include "sp/ui/AdbTasks.h"
#include "sp/ui/DualSessionPage.h"
#include "sp/ui/FloatingSessionWindow.h"
#include "sp/ui/MainWindow.h"
#include "sp/ui/SessionTab.h"
#include "sp/ui/TrayController.h"
#include "sp/ui/VideoView.h"
#include "sp/ui/WirelessSwitcher.h"
#include "sp/video/Recorder.h"

#include <QGuiApplication>
#include <QScreen>
#include <QTabWidget>
#include <QTimer>

#include <algorithm>

namespace sp::ui {

namespace {

constexpr int kAdbConnectTimeoutMs = 5000;
// Lands before the session's 2 s reconnect delay ends and it deploys again (that deploy's own adb
// calls would otherwise race a still-pending `adb connect`).
constexpr int kAdbReconnectTimeoutMs = 1500;

} // namespace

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
    , m_switcher(new WirelessSwitcher(QStringLiteral("Force Wireless: "), WirelessSwitcher::NoAddress::Fail, this))
{
    connect(m_switcher, &WirelessSwitcher::log, this, &NativeSessionManager::log);
    connect(m_window, &MainWindow::fullscreenToggled, this, &NativeSessionManager::syncFullscreen);
    // Switching tabs shows that tab's status (a background tab's changes only move its dot).
    connect(m_window->tabs(), &QTabWidget::currentChanged, this, [this](int index) {
        showStatusOf(m_window->tabs()->widget(index));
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
    delete m_dual;   // empty by now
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
    const QWidget* tab = page == m_dual.data() ? m_dual->activeTab() : page;
    for (const auto& [serial, e] : m_entries)
        if (e->tab == tab)
            return serial;
    return {};
}

QStringList NativeSessionManager::serialsOfPage(const QWidget* page) const
{
    QStringList out;
    if (page && page == m_dual.data())
        out << serialOfTab(m_dual->left()) << serialOfTab(m_dual->right());
    else
        out << serialOfTab(page);
    out.removeAll(QString());
    return out;
}

// ── dual pane ────────────────────────────────────────────────────────────────

QWidget* NativeSessionManager::pageOf(SessionTab* tab) const
{
    if (m_dual && m_dual->contains(tab))
        return m_dual;
    return tab;
}

SessionTab* NativeSessionManager::activeTabOf(QWidget* page) const
{
    return page && page == m_dual.data() ? m_dual->activeTab() : qobject_cast<SessionTab*>(page);
}

SessionTab* NativeSessionManager::currentPartner(const SessionTab* tab) const
{
    const bool paired = m_dual && m_dual->contains(tab) && m_window->tabs()->currentWidget() == m_dual.data();
    return paired ? m_dual->other(tab) : nullptr;
}

void NativeSessionManager::updateDots(SessionTab* tab)
{
    if (m_dual && m_dual->contains(tab))
        m_window->setSessionTabDots(m_dual, m_dual->left()->statusColor(), m_dual->right()->statusColor());
    else
        m_window->setSessionTabDot(tab, tab->statusColor());
}

void NativeSessionManager::showStatusOf(QWidget* page)
{
    const SessionTab* tab = activeTabOf(page);
    if (tab && !serialOfTab(tab).isEmpty())
        m_window->setStatus(tab->statusText(), tab->statusColor());
}

void NativeSessionManager::setPair(const QString& leftSerial, const QString& rightSerial)
{
    m_pairLeft = leftSerial;
    m_pairRight = rightSerial;
    updatePair();
}

void NativeSessionManager::updatePair()
{
    const Entry* l = entry(m_pairLeft);
    const Entry* r = entry(m_pairRight);
    const bool wanted = l && r && l != r && l->tab && r->tab && !l->floating && !r->floating;
    if (wanted && m_dual && m_dual->left() == l->tab && m_dual->right() == r->tab)
        return;
    splitPair();
    if (!wanted)
        return;

    QTabWidget* tabs = m_window->tabs();
    SessionTab* left = l->tab;
    SessionTab* right = r->tab;
    QWidget* previous = tabs->currentWidget();
    const bool current = previous == left || previous == right;
    const int at = std::min(tabs->indexOf(left), tabs->indexOf(right));
    tabs->setUpdatesEnabled(false);
    tabs->removeTab(tabs->indexOf(left));   // the pages only; the widgets move on
    tabs->removeTab(tabs->indexOf(right));
    auto* page = new DualSessionPage(left, right);
    page->setActiveTab(previous == right ? right : left);
    m_dual = page;
    connect(page, &DualSessionPage::activeChanged, this, [this, page] {
        if (m_window->tabs()->currentWidget() == page)
            showStatusOf(page);
    });
    m_window->insertSessionTab(at, page, QStringLiteral("%1 / %2").arg(l->title, r->title), left->statusColor());
    updateDots(left);
    if (!current)
        tabs->setCurrentWidget(previous);
    tabs->setUpdatesEnabled(true);
    if (current)
        page->activeTab()->view()->setFocus(Qt::OtherFocusReason);
}

// Both phones back into tabs of their own, where the dual page was.
void NativeSessionManager::splitPair()
{
    if (!m_dual)
        return;
    QTabWidget* tabs = m_window->tabs();
    DualSessionPage* page = m_dual;
    SessionTab* active = page->activeTab();
    SessionTab* const panes[] = {page->left(), page->right()};
    QWidget* previous = tabs->currentWidget();
    const bool current = previous == page;
    int at = tabs->indexOf(page);
    m_dual = nullptr;
    disconnect(page, nullptr, this, nullptr);
    tabs->setUpdatesEnabled(false);
    tabs->removeTab(at);
    for (SessionTab* tab : panes) {
        page->take(tab);
        m_window->insertSessionTab(at++, tab, tab->windowTitle(), tab->statusColor());
    }
    page->deleteLater();
    tabs->setCurrentWidget(current ? active : previous);
    tabs->setUpdatesEnabled(true);
    if (current)
        active->view()->setFocus(Qt::OtherFocusReason);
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
    connect(tab, &SessionTab::recordingStoppedByUser, this, [this, serial] {
        if (Entry* e = entry(serial))
            e->recordPending = false;   // a Retry after a failed first deploy must not start it again
    });
    connect(tab, &SessionTab::statusChanged, this, [this, tab](const QString& text, const QColor& dot) {
        updateDots(tab);
        // The status bar shows the current tab only; of a dual pane tab, its active phone.
        if (activeTabOf(m_window->tabs()->currentWidget()) == tab)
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
        const QString out = adbResultText(r, timeoutMs);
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
    adbparse::DeviceEntry entry;
    entry.serial = usbSerial;
    if (entry.isWireless()) {
        // ip:port or an mDNS serial: already on Wi-Fi. `adb tcpip` would restart its adbd and drop
        // the very connection the mirror is about to use.
        emit log(QStringLiteral("Force Wireless: %1 is already connected over Wi-Fi.").arg(usbSerial), usbSerial, color);
        if (done)
            done(QString());
        return;
    }
    emit log(QStringLiteral("Force Wireless: switching %1 from USB to Wi-Fi (adb tcpip %2)…").arg(usbSerial).arg(WirelessSwitcher::kPort),
             usbSerial, color);
    m_switcher->start(adb, usbSerial, color,
                      [this, usbSerial, color, done = std::move(done)](const QString& endpoint, const QString& failedStep) {
        if (!failedStep.isEmpty())
            emit log(QStringLiteral("WARNING: Force Wireless: %1 failed — mirroring over USB").arg(failedStep), usbSerial, color);
        if (done)
            done(endpoint);
    });
}

bool NativeSessionManager::isSwitching(const QString& usbSerial) const
{
    return m_switcher->isSwitching(usbSerial);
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
    m_switcher->cancelAll();   // `done` never runs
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
        m_window->tabs()->setCurrentWidget(pageOf(e->tab));
        if (m_dual && m_dual->contains(e->tab)) {   // the active phone is the one with the keyboard
            m_dual->setActiveTab(e->tab);
            e->tab->view()->setFocus(Qt::OtherFocusReason);
        }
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
        SessionTab* partner = currentPartner(e->tab);
        // The keyboard outside the dual page (the user types in the sidebar) stays there.
        QPointer<QWidget> typing = partner ? m_window->focusWidget() : nullptr;
        if (typing && m_dual->isAncestorOf(typing))
            typing = nullptr;
        if (pageOf(e->tab) != e->tab)
            splitPair();
        const int index = tabs->indexOf(e->tab);
        if (index >= 0)
            tabs->removeTab(index);
        delete e->tab;
        if (partner) {   // it stays on screen, not whichever tab was next to the removed one
            tabs->setCurrentWidget(partner);
            (typing ? typing.data() : partner->view())->setFocus(Qt::OtherFocusReason);
        }
    }
    delete e->floating;   // after its tab (its central widget)
    e->session.reset();
    emit ended(serial);
    emit changed();
}

void NativeSessionManager::syncFullscreen()
{
    const bool on = m_window->isFullscreenMode();
    // A visible tab takes the focus as it goes full screen: the active phone gets it back.
    SessionTab* active = m_dual && m_dual->isVisible() ? m_dual->activeTab() : nullptr;
    for (auto& [serial, e] : m_entries)
        if (e->tab && !e->floating)
            e->tab->setFullscreen(on);
    if (on && active) {
        active->view()->setFocus(Qt::OtherFocusReason);
        m_dual->setActiveTab(active);
    }
}

void NativeSessionManager::detach(const QString& serial)
{
    Entry* e = entry(serial);
    if (!e || !e->tab || e->floating)
        return;
    SessionTab* tab = e->tab;
    const bool shown = tab->isVisible();
    const QPoint at = tab->mapToGlobal(QPoint(0, 0));
    SessionTab* partner = currentPartner(tab);
    if (pageOf(tab) != tab) {
        splitPair();   // forms again when this one docks
        if (partner)
            m_window->tabs()->setCurrentWidget(tab);   // laid out as a whole tab: the new window's size
    }
    // Its own window starts windowed. Floating first: the tab's full screen only mirrors the main
    // window's (a detach in full screen is of a background tab, from the Console's tab bar), so
    // the main window and the other tabs stay as they are.
    tab->setFloating(true);
    if (tab->isFullscreen())
        tab->setFullscreen(false);
    QTabWidget* tabs = m_window->tabs();
    const int index = tabs->indexOf(tab);
    if (index > 0)
        tabs->removeTab(index);   // the page only; the widget moves on
    if (partner)
        tabs->setCurrentWidget(partner);
    auto* window = new FloatingSessionWindow(tab);   // reparents it: same tab, view and session
    e->floating = window;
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
    updatePair();
    if (!m_window->isVisible() || m_window->isMinimized())
        showRestored(m_window);   // hidden in the tray or minimised: the mirror must not vanish
    m_window->raise();
    m_window->activateWindow();
    tab->view()->setFocus(Qt::OtherFocusReason);
}

} // namespace sp::ui
