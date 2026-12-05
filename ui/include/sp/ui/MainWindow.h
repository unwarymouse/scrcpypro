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
// Session tabs can be dragged into any order; the Console stays at index 0 (a press on it only
// selects it, a drag of a session tab stops right after it, and any other move that would
// displace it is undone). Middle-click on a session tab = tabCloseRequested(); double-click on
// one = detachRequested() (queued, so the receiver may take the page out of the tab bar). The
// Console is never closable, movable or detachable.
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
    // Like addSessionTab() at `index` (at least 1: never before the Console); returns the index.
    int insertSessionTab(int index, QWidget* page, const QString& title, const QColor& dot);
    void setStatus(const QString& text, const QColor& dot);   // header dot + label, and the status bar line
    void setTitleForSessions(int n, const QString& singleIp);  // "scrcpy pro", "scrcpy pro — <ip>", "scrcpy pro — N devices"
    void setSessionTabDot(QWidget* page, const QColor& dot);   // the tab's state dot; ignored for unknown pages
    // The header's "scrcpy pro" label: Settings::uiFontColor (the Python launcher's _apply_ui_color).
    // Set from `settings` at construction; AppController applies changes and previews.
    void setTitleColor(const QString& color);

    bool isFullscreenMode() const { return m_fullscreen; }

public slots:
    // Full screen + chrome hidden (see above); emits fullscreenToggled() when it changes. F11 toggles.
    // Leaving it returns to a maximised window if the window was maximised before.
    void setFullscreenMode(bool on);

signals:
    void tabCloseRequested(int index);   // never for the Console tab (close button, middle-click, Ctrl+W)
    void detachRequested(int index);     // never for the Console tab (double-click)
    void settingsRequested();
    void fullscreenToggled();
    void quitRequested();

protected:
    // Stores geometry + splitter state in Settings, emits quitRequested() (the controller stops the
    // sessions and saves), accepts.
    void closeEvent(QCloseEvent* event) override;
    // The tab bar: middle-click close, the Console pinned at index 0 (see above).
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    QWidget* buildHeader(Fonts* fonts);
    QWidget* buildStatusBar(Fonts* fonts);
    void toggleFullscreen();
    void updateChrome();
    void closeCurrentTab();
    void keepConsoleFirst();

    Settings* m_settings;
    Sidebar* m_sidebar = nullptr;
    ConsoleWidget* m_console = nullptr;
    QTabWidget* m_tabs = nullptr;
    QSplitter* m_splitter = nullptr;
    QWidget* m_header = nullptr;
    QWidget* m_statusBar = nullptr;
    bool m_fullscreen = false;
    bool m_wasMaximized = false;   // before full screen: restored when it ends
    QLabel* m_statusDot = nullptr;
    QLabel* m_titleLabel = nullptr;
    QLabel* m_statusLabel = nullptr;
    QLabel* m_barLabel = nullptr;
    int m_middlePressIndex = -1;   // the tab a middle-click started on
    int m_grabOffset = -1;         // a session tab's left-button press: mouse x - the tab's left edge
    bool m_reposting = false;      // inside the clamped re-send of a drag move
};

} // namespace sp::ui
