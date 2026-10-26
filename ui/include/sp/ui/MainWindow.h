#pragma once

#include <QColor>
#include <QMainWindow>
#include <QString>

class QCloseEvent;
class QLabel;
class QSplitter;
class QTabWidget;

namespace sp {
class Settings;
}

namespace sp::ui {

class ConsoleWidget;
class Fonts;
class Sidebar;

// The main window (_build_right_panel / _build_status_bar of the Python launcher): a splitter with
// the Sidebar on the left and, on the right, a header (status dot, "scrcpy pro", status text,
// ⚙ Settings) over the tab area, then a one-line status bar. Tab 0 is the Console and has no close
// button; session tabs added with addSessionTab() are closable.
//
// Purely layout, shortcuts and persistence: F11 toggles full screen, Ctrl+W asks to close the
// current session tab (F5/F6 are the Sidebar's window-wide shortcuts). In full screen a session
// tab gets the whole screen: the sidebar, header, tab bar and status bar are hidden while the
// current tab is a session tab (no reparenting; the tab hides its own toolbar). The geometry and splitter
// state are restored from `settings` at construction and written back into it by closeEvent();
// saving the file is up to the quitRequested() receiver (AppController::shutdown), so it happens
// once. `settings` and `fonts` must outlive the window; `fonts` may be null.
class MainWindow : public QMainWindow {
    Q_OBJECT
public:
    MainWindow(Settings* settings, Fonts* fonts, QWidget* parent = nullptr);

    Sidebar* sidebar() { return m_sidebar; }
    ConsoleWidget* console() { return m_console; }
    QTabWidget* tabs() { return m_tabs; }   // tab 0 = Console (not closable, no close button)

    int addSessionTab(QWidget* page, const QString& title, const QColor& dot);   // closable, made current; returns index
    void setStatus(const QString& text, const QColor& dot);   // header dot + label, and the status bar line
    void setTitleForSessions(int n, const QString& singleIp);  // "scrcpy pro", "scrcpy pro — <ip>", "scrcpy pro — N devices"
    void setSessionTabDot(QWidget* page, const QColor& dot);   // the tab's state dot; ignored for unknown pages

    bool isFullscreenMode() const { return m_fullscreen; }

public slots:
    // Full screen + chrome hidden (see above); emits fullscreenToggled() when it changes. F11 toggles.
    void setFullscreenMode(bool on);

signals:
    void tabCloseRequested(int index);   // never for the Console tab
    void settingsRequested();
    void fullscreenToggled();
    void quitRequested();

protected:
    // Stores geometry + splitter state in Settings, emits quitRequested() (the controller stops the
    // sessions and saves), accepts.
    void closeEvent(QCloseEvent* event) override;

private:
    QWidget* buildHeader(Fonts* fonts);
    QWidget* buildStatusBar(Fonts* fonts);
    void toggleFullscreen();
    void updateChrome();
    void closeCurrentTab();

    Settings* m_settings;
    Sidebar* m_sidebar = nullptr;
    ConsoleWidget* m_console = nullptr;
    QTabWidget* m_tabs = nullptr;
    QSplitter* m_splitter = nullptr;
    QWidget* m_header = nullptr;
    QWidget* m_statusBar = nullptr;
    bool m_fullscreen = false;
    QLabel* m_statusDot = nullptr;
    QLabel* m_statusLabel = nullptr;
    QLabel* m_barLabel = nullptr;
};

} // namespace sp::ui
