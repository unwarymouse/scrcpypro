#include "sp/ui/NativeSessionManager.h"

#include "sp/adb/AdbClient.h"
#include "sp/session/ScrcpySession.h"
#include "sp/ui/MainWindow.h"
#include "sp/ui/SessionTab.h"
#include "sp/ui/VideoView.h"

#include <QTabWidget>
#include <QTimer>

namespace sp::ui {

namespace {

constexpr int kAdbConnectTimeoutMs = 5000;

} // namespace

struct NativeSessionManager::Entry {
    QString serial;
    QColor color;
    quint64 token = 0;             // tells this entry from a later one on the same serial
    std::unique_ptr<ScrcpySession> session;
    QPointer<SessionTab> tab;      // a page of the main window's tab widget; deleted by remove()
    bool userStopped = false;
    bool streamedOnce = false;
    bool removalQueued = false;
};

NativeSessionManager::NativeSessionManager(MainWindow* window, Fonts* fonts, QObject* parent)
    : QObject(parent)
    , m_window(window)
    , m_fonts(fonts)
{
    connect(m_window, &MainWindow::fullscreenToggled, this, &NativeSessionManager::syncFullscreen);
}

NativeSessionManager::~NativeSessionManager()
{
    for (auto& [serial, e] : m_entries) {
        disconnect(e->session.get(), nullptr, this, nullptr);
        delete e->tab;          // detaches the view first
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
                                const QString& serverJarPath, const QString& title, const QColor& color)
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
    e->session = std::make_unique<ScrcpySession>(adb, serial, options, serverJarPath);
    if (m_portFirst > 0)
        e->session->setPortRange(m_portFirst, m_portLast);
    ScrcpySession* session = e->session.get();
    connect(session, &ScrcpySession::log, this, [this, serial, color](const QString& line) { emit log(line, serial, color); });
    connect(session, &ScrcpySession::stateChanged, this, [this, serial] { onStateChanged(serial); });

    auto* tab = new SessionTab(session, m_fonts);
    e->tab = tab;
    tab->setSessionColor(color);
    tab->setScreenshotDir(m_screenshotDir);
    connect(tab, &SessionTab::log, this, [this, serial, color](const QString& line) { emit log(line, serial, color); });
    connect(tab, &SessionTab::closeRequested, this, [this, serial] { stop(serial); });
    connect(tab, &SessionTab::fullscreenRequested, m_window, &MainWindow::setFullscreenMode);
    connect(tab, &SessionTab::statusChanged, this, [this, tab](const QString& text, const QColor& dot) {
        m_window->setSessionTabDot(tab, dot);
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
    QPointer<NativeSessionManager> self(this);
    const quint64 token = e->token;
    adb->run({QStringLiteral("connect"), serial}, kAdbConnectTimeoutMs, [self, serial, token, color](const AdbResult& r) {
        if (!self)
            return;
        Entry* e = self->entry(serial);
        if (!e || e->token != token)
            return;
        QString out = r.failedToStart ? QStringLiteral("adb failed to start")
                      : r.timedOut    ? QStringLiteral("timed out")
                                      : r.combined();
        emit self->log(QStringLiteral("adb connect %1 → %2").arg(serial, out.isEmpty() ? QStringLiteral("no output") : out),
                       serial, color);
        if (e->userStopped)
            self->remove(serial);
        else
            self->startSession(serial);
    });
    return true;
}

void NativeSessionManager::startSession(const QString& serial)
{
    if (Entry* e = entry(serial))
        e->session->start();
}

void NativeSessionManager::onStateChanged(const QString& serial)
{
    Entry* e = entry(serial);
    if (!e)
        return;
    const ScrcpySession::State state = e->session->state();
    if (state == ScrcpySession::State::Streaming && !e->streamedOnce) {
        e->streamedOnce = true;
        emit firstStreaming(serial);
    } else if (state == ScrcpySession::State::Stopped && e->userStopped && !e->removalQueued) {
        e->removalQueued = true;   // not inside the session's own signal
        QTimer::singleShot(0, this, [this, serial] { remove(serial); });
    }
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
    for (const QString& serial : serials())
        stop(serial);
}

void NativeSessionManager::retry(const QString& serial)
{
    Entry* e = entry(serial);
    if (!e)
        return;
    if (e->tab)
        m_window->tabs()->setCurrentWidget(e->tab);
    if (e->session->state() == ScrcpySession::State::Stopped && !e->userStopped)
        e->session->start();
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
    e->session.reset();
    emit ended(serial);
    emit changed();
}

void NativeSessionManager::syncFullscreen()
{
    const bool on = m_window->isFullscreenMode();
    for (auto& [serial, e] : m_entries)
        if (e->tab)
            e->tab->setFullscreen(on);
}

} // namespace sp::ui
