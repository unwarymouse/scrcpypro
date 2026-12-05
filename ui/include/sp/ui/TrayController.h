#pragma once

#include <QObject>
#include <QPointer>
#include <QSystemTrayIcon>

#include <memory>

class QMainWindow;
class QMenu;
class QWidget;

namespace sp::ui {

// Shows a top-level window hidden in the tray or minimised again in the state it had before
// (maximised or full screen stay so, unlike showNormal()), raised and activated.
void showRestored(QWidget* window);

// Minimise-to-tray for the main window: when a system tray exists, minimising the window hides it
// behind a tray icon (Show / Quit menu; a click or double-click restores it). Without a tray every
// call is a no-op and minimising stays a plain minimise. The icon goes as soon as the window
// shows again, however that happens (the icon, its menu, or a re-docked session tab).
class TrayController : public QObject {
    Q_OBJECT
public:
    explicit TrayController(QMainWindow* win, QObject* parent = nullptr);
    ~TrayController() override;

    bool available() const { return m_available; }   // QSystemTrayIcon::isSystemTrayAvailable() at construction
    void minimizeToTray();                           // show the icon, toast, hide the window
    void setAutoMinimize(bool on) { m_autoMinimize = on; }   // Settings::minimizeToTray (default on)
    void hide();                                     // remove the tray icon (shutdown); no-op without one

signals:
    void quitRequested();   // tray menu "Quit"

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    void ensureTray();
    void restore();
    void onActivated(QSystemTrayIcon::ActivationReason reason);

    QPointer<QMainWindow> m_win;
    bool m_available = false;
    bool m_autoMinimize = true;
    QSystemTrayIcon* m_tray = nullptr;   // child of this, created on first use
    std::unique_ptr<QMenu> m_menu;       // QSystemTrayIcon does not own its context menu
};

} // namespace sp::ui
