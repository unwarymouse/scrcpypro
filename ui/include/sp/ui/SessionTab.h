#pragma once

#include "sp/session/ScrcpySession.h"

#include <QColor>
#include <QPointer>
#include <QString>
#include <QWidget>

#include <functional>

class QAction;
class QFrame;
class QHBoxLayout;
class QLabel;
class QPushButton;
class QShortcut;
class QTimer;
class QToolBar;
class QToolButton;

namespace sp::ui {

class Fonts;
class AudioOutput;
class StatsOverlay;
class VideoView;

// One native session's tab page: a button column (Detach, Home, Back, Recents, Power, Screen on/off, Volume+,
// Volume−, Rotate, Screenshot, Record, Keyboard capture, Fullscreen, Stats, Mute) left of the VideoView, with an
// overlay on the view while not streaming ("Deploying…", "Connecting…", "Reconnecting (attempt
// n/3)…", "Error: …" with Retry and Close).
//
// Every VideoView signal becomes a proto:: control message sent through the session (touch moves
// and scrolls droppable, moves coalesced per pointer); toolbar buttons never take focus, so the
// view keeps the keyboard. Keyboard capture is on by default (application shortcuts such as F11
// and Ctrl+W reach the device while the view has focus); the toolbar toggle or Ctrl+Alt+Esc
// turns it off. Escape leaves full screen only while capture is off. Entering full screen with
// capture on shows a 4 s hint on the video ("Ctrl+Alt+Esc releases the keyboard, then Esc or F11
// leaves full screen").
// The Stats toggle shows a StatsOverlay in the video's top-left corner (hidden by default).
//
// Record toggles ScrcpySession::startRecording() (file from the record picker, container by its
// extension) / stopRecording(). While recording the button reads "⏺ REC" in red and a red
// "REC <file name>" label (elided to the column's width) sits under the buttons (also in statusText()); recordingFailed() becomes
// an "ERROR: …" console line and a Toast.
//
// The buttons are QActions of a QToolBar with short labels (tooltips say the rest); each one's
// QToolButton keeps the object name (detachButton, homeButton, ...). The toolbar is vertical, all
// buttons the column's width; when the tab is shorter than the column, the last ones move into the
// menu of its » button, so the column never dictates the window's minimum height. Detach/Dock comes
// first: a short window always shows it.
//
// Detach ("⇱ Detach") emits detachRequested(); while the tab sits in its own window
// (setFloating(true)) the same button reads "⇲ Dock" and emits dockRequested(). The owner moves
// the widget; the tab, its view and the session stay the same.
//
// `session` must outlive the tab (the controller deletes the tab first); `fonts` may be null.
class SessionTab : public QWidget {
    Q_OBJECT
public:
    SessionTab(ScrcpySession* session, Fonts* fonts, QWidget* parent = nullptr);
    ~SessionTab() override;   // detaches the view from the session

    VideoView* view() { return m_view; }
    ScrcpySession* session() { return m_session; }

    // Full screen without reparenting: hides the toolbar here and emits fullscreenRequested() so
    // the window hides its own chrome. No-op when unchanged.
    void setFullscreen(bool on);
    bool isFullscreen() const { return m_fullscreen; }

    void setCaptureKeyboard(bool on);   // also the toolbar toggle's state
    bool captureKeyboard() const { return m_capture; }

    // In a FloatingSessionWindow: the Detach button becomes Dock. Set by the owner.
    void setFloating(bool on);
    bool isFloating() const { return m_floating; }

    // Where the tab sits in a DualSessionPage: Left has its buttons left and its video against the
    // right edge, Right mirrors that, so the two videos meet in the middle. Single = a tab of its own.
    enum class Pane { Single, Left, Right };
    void setPane(Pane pane);
    Pane pane() const { return m_pane; }

    // The stats overlay and the toolbar's Stats toggle; no statsToggled() (that is the user's click).
    void setShowStats(bool on);
    bool showStats() const;
    // The session's sound on this PC (options.audio); null without that option.
    AudioOutput* audioOutput() const;

    // The tab dot while streaming (the session colour).
    void setSessionColor(const QColor& color);
    QString statusText() const;   // "connecting → <serial>", "connected → …", "reconnecting → … (attempt 1/3)", "error → …: <reason>"
    QColor statusColor() const;   // the tab dot for the current state

    // Screenshots go to `dir` (empty = the Pictures folder) unless the picker says otherwise.
    void setScreenshotDir(const QString& dir);
    // Asks for the file (`suggested` = default path); "" cancels. Default: a QFileDialog.
    void setScreenshotPathPicker(std::function<QString(const QString& suggested)> picker);
    // Recordings are suggested in `dir` (empty = the Videos folder) unless the picker says otherwise.
    void setRecordDir(const QString& dir);
    // Asks for the recording file (`suggested` = default path); "" cancels. Default: a QFileDialog.
    void setRecordPathPicker(std::function<QString(const QString& suggested)> picker);
    // What the overlay's Retry does. Default: session()->start().
    void setRetryHandler(std::function<void()> handler);

public slots:
    // "<screenshotDir>/screenshot-<serial>-<stamp>.png" via the picker, Decoder::toImage of the
    // view's last frame, then a log line and a Toast.
    void saveScreenshot();
    // The Record button: picker -> startRecording(), or stopRecording() when recording.
    void toggleRecording();

signals:
    void closeRequested();                 // the overlay's Close button (after an error)
    void log(const QString& line);
    void fullscreenRequested(bool on);
    void statusChanged(const QString& text, const QColor& dot);
    void statsToggled(bool on);   // the user clicked the Stats toggle (the app remembers it)
    void detachRequested();       // the Detach button while docked
    void dockRequested();         // the same button while floating
    void recordingStoppedByUser();   // the Record button stopped a recording (not a failure or session end)

protected:
    // A column button's font changed (Fonts::apply): the column's width follows.
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    QWidget* buildToolbar(Fonts* fonts);
    // A vertical QToolBar centres each button at its own width: give them all the widest one's.
    void equalizeButtonWidths();
    // An action of `bar` (shown in the » menu when it does not fit) whose button is `objectName`.
    QAction* addButton(QToolBar* bar, const char* objectName, const QString& text, const QString& tip,
                       bool checkable = false);
    void wireView();
    void sendKeyPress(qint32 keycode);   // Down + Up
    void onStateChanged(ScrcpySession::State state);
    void updateRecordUi();
    void updateOverlay();
    void retry();

    QPointer<ScrcpySession> m_session;
    VideoView* m_view = nullptr;
    QHBoxLayout* m_layout = nullptr;   // button column, then the video
    Pane m_pane = Pane::Single;
    QWidget* m_toolbar = nullptr;   // the button column (objectName sessionToolbar)
    QToolBar* m_buttons = nullptr;
    bool m_equalizeQueued = false;   // one equalizeButtonWidths() for a burst of font changes
    QFrame* m_overlay = nullptr;
    QLabel* m_overlayLabel = nullptr;
    QPushButton* m_retryButton = nullptr;
    QPushButton* m_closeButton = nullptr;
    QAction* m_screenAction = nullptr;
    QAction* m_captureAction = nullptr;
    QAction* m_fullscreenAction = nullptr;
    QAction* m_statsAction = nullptr;
    QAction* m_muteAction = nullptr;
    AudioOutput* m_audio = nullptr;
    QAction* m_recordAction = nullptr;
    QAction* m_detachAction = nullptr;
    QLabel* m_recordLabel = nullptr;
    StatsOverlay* m_stats = nullptr;
    QShortcut* m_escape = nullptr;
    QLabel* m_fullscreenHint = nullptr;
    QTimer* m_hintTimer = nullptr;

    QColor m_sessionColor;
    QString m_error;   // the last errorOccurred() reason, cleared when the session starts again
    bool m_fullscreen = false;
    bool m_floating = false;
    bool m_capture = true;
    bool m_screenOn = true;
    QString m_screenshotDir;
    std::function<QString(const QString&)> m_screenshotPicker;
    QString m_recordDir;
    std::function<QString(const QString&)> m_recordPicker;
    std::function<void()> m_retryHandler;
};

} // namespace sp::ui
