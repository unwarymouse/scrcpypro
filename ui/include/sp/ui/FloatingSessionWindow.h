#pragma once

#include <QMainWindow>
#include <QPointer>

class QCloseEvent;

namespace sp::ui {

class SessionTab;

// A detached session: one SessionTab (the same widget, reparented out of the main window's tab
// area, so the session and its VideoView carry on) as the central widget of its own top-level
// window titled "<device> — scrcpy pro" (the tab's windowTitle(), else its serial).
//
// The window's close button and the tab's Dock action emit dockRequested(); the close itself is
// ignored (re-dock, not stop). To really close it (shutdown), hide() or delete it. Full screen is
// this window's own: the tab's Fullscreen button, Escape and F11 toggle it (the main window's F11
// does not reach a floating tab). The owner (NativeSessionManager) deletes the window.
class FloatingSessionWindow : public QMainWindow {
    Q_OBJECT
public:
    explicit FloatingSessionWindow(SessionTab* tab, QWidget* parent = nullptr);

    SessionTab* tab() const { return m_tab; }
    // Leaves full screen, disconnects and reparents the tab to nullptr and returns it (for re-dock);
    // the window is empty afterwards. Null when already taken.
    SessionTab* takeTab();

signals:
    void dockRequested();   // close button, or the tab's Dock action

protected:
    void closeEvent(QCloseEvent* event) override;   // emits dockRequested(), ignores the close

private:
    void setFullscreenMode(bool on);

    QPointer<SessionTab> m_tab;
    bool m_wasMaximized = false;   // restored when full screen ends
};

} // namespace sp::ui
