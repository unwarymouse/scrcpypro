#include "sp/ui/TrayController.h"

#include "sp/ui/Theme.h"
#include "sp/ui/Toast.h"

#include <QEvent>
#include <QGuiApplication>
#include <QMainWindow>
#include <QMenu>
#include <QTimer>

namespace sp::ui {

void showRestored(QWidget* window)
{
    if (!window)
        return;
    // Qt keeps the maximised / full-screen bits while a window is minimised (and hidden).
    window->setWindowState((window->windowState() & ~Qt::WindowMinimized) | Qt::WindowActive);
    window->show();   // unlike showNormal(), keeps that state
    window->raise();
    window->activateWindow();
}

TrayController::TrayController(QMainWindow* win, QObject* parent)
    : QObject(parent)
    , m_win(win)
    , m_available(QSystemTrayIcon::isSystemTrayAvailable())
{
    if (m_win)
        m_win->installEventFilter(this);
}

TrayController::~TrayController()
{
    delete m_tray;   // before m_menu, which it points at
}

void TrayController::minimizeToTray()
{
    if (!m_available || !m_win)
        return;
    ensureTray();
    m_tray->show();
    Toast::show(QGuiApplication::applicationDisplayName(),
                QStringLiteral("Minimized to system tray.\nClick the icon to restore."));
    m_win->hide();
}

void TrayController::hide()
{
    if (m_tray)
        m_tray->hide();
}

bool TrayController::eventFilter(QObject* watched, QEvent* event)
{
    if (watched == m_win && event->type() == QEvent::WindowStateChange && m_available && m_autoMinimize
        && m_win->isMinimized()) {
        // Hiding inside the state change confuses the window manager; do it on the next turn.
        QTimer::singleShot(0, this, &TrayController::minimizeToTray);
    }
    if (watched == m_win && event->type() == QEvent::Show && m_tray)
        m_tray->hide();   // back on screen by any way (e.g. a re-docked tab): no stale icon
    return QObject::eventFilter(watched, event);
}

void TrayController::ensureTray()
{
    if (m_tray)
        return;
    m_tray = new QSystemTrayIcon(theme::appIcon(), this);
    m_tray->setToolTip(QGuiApplication::applicationDisplayName());
    m_menu = std::make_unique<QMenu>();
    connect(m_menu->addAction(QStringLiteral("Show")), &QAction::triggered, this, &TrayController::restore);
    connect(m_menu->addAction(QStringLiteral("Quit")), &QAction::triggered, this, &TrayController::quitRequested);
    m_tray->setContextMenu(m_menu.get());
    connect(m_tray, &QSystemTrayIcon::activated, this, &TrayController::onActivated);
}

void TrayController::restore()
{
    showRestored(m_win);   // a maximised or full-screen window comes back as it was
    if (m_tray)
        m_tray->hide();
}

void TrayController::onActivated(QSystemTrayIcon::ActivationReason reason)
{
    if (reason == QSystemTrayIcon::Trigger || reason == QSystemTrayIcon::DoubleClick)
        restore();
}

} // namespace sp::ui
