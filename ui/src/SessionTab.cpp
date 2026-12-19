#include "sp/ui/SessionTab.h"

#include "sp/protocol/Constants.h"
#include "sp/protocol/ControlMessage.h"
#include "sp/video/Decoder.h"
#include "sp/video/Recorder.h"
#include "sp/ui/AudioOutput.h"
#include "sp/ui/Fonts.h"
#include "sp/ui/HidKeyMap.h"
#include "sp/ui/StatsOverlay.h"
#include "sp/ui/Theme.h"
#include "sp/ui/Toast.h"
#include "sp/ui/VideoView.h"

#include <QAction>
#include <QClipboard>
#include <QDateTime>
#include <QDir>
#include <QFileInfo>
#include <QFileDialog>
#include <QFont>
#include <QFrame>
#include <QGridLayout>
#include <QGuiApplication>
#include <QHBoxLayout>
#include <QIcon>
#include <QImage>
#include <QKeySequence>
#include <QLabel>
#include <QPainter>
#include <QPixmap>
#include <QPushButton>
#include <QShortcut>
#include <QSignalBlocker>
#include <QStandardPaths>
#include <QTimer>
#include <QToolBar>
#include <QToolButton>
#include <QVBoxLayout>

#include <algorithm>

namespace sp::ui {

using proto::KeyAction;
using proto::MotionAction;
using State = ScrcpySession::State;

namespace {

constexpr float kScrollNotchFraction = 16.0f;   // one wheel notch = 1/16 (ControlMessage.h)
constexpr int kFullscreenHintMs = 4000;
constexpr const char* kRecordRed = "#da3633";
const QString kRecordIdleText = QStringLiteral("Record");
const QString kRecordActiveText = QStringLiteral("\u23FA REC");
const QString kDetachText = QStringLiteral("\u21F1 Detach");
const QString kDockText = QStringLiteral("\u21F2 Dock");
const QString kDetachTip = QStringLiteral("Move this device into its own window (or double-click its tab)");
const QString kDockTip = QStringLiteral("Put this device back into a tab of the main window (or close this window)");

// `edge`: the column's side that faces the video ("right", or "left" in a right-hand pane).
QString toolbarStyle(const QString& edge)
{
    return QStringLiteral(
               "QFrame#sessionToolbar { background: %1; border-%8: 1px solid %2; }"
               "QToolBar#sessionButtons { background: transparent; border: none; spacing: 5px; padding: 0px; }"
               "QToolButton#qt_toolbar_ext_button { padding: 0px; border: none; }"
               "QToolButton { background: transparent; border: 1px solid %2; border-radius: 4px;"
               "  padding: 3px 8px; color: %3; }"
               "QToolButton:hover { background: %2; color: %4; }"
               "QToolButton:checked { background: %5; border-color: %6; color: %4; }"
               "QToolButton#recordButton:checked { background: %7; border-color: %7; color: #ffffff; }"
               "QLabel#recordLabel { color: %7; background: transparent; font-weight: bold; }")
        .arg(QLatin1String(theme::kBgPanel), QLatin1String(theme::kBorder), QLatin1String(theme::kTextSec),
             QLatin1String(theme::kTextPri), QLatin1String(theme::kSelected), QLatin1String(theme::kAccent),
             QLatin1String(kRecordRed), edge);
}

// The column's » button (pointing down): the style's own arrow is dark on the dark theme. 12 px
// tall, the style's toolbar extension extent, so it is drawn unscaled.
QIcon overflowIcon()
{
    QPixmap pm(18, 12);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    p.setRenderHint(QPainter::TextAntialiasing);
    QFont font = p.font();
    font.setPixelSize(16);
    font.setBold(true);
    p.setFont(font);
    p.setPen(QColor(theme::kTextPri));
    p.translate(18, 0);
    p.rotate(90);
    p.drawText(QRect(0, 0, 12, 18), Qt::AlignCenter, QStringLiteral("\u00BB"));
    return QIcon(pm);
}

QString overlayStyle()
{
    return QStringLiteral(
               "QFrame#overlay { background: rgba(14, 17, 23, 220); border: 1px solid %1; border-radius: 8px; }"
               "QLabel#overlayLabel { color: %2; background: transparent; }"
               "QPushButton { padding: 4px 14px; }")
        .arg(QLatin1String(theme::kBorder), QLatin1String(theme::kTextPri));
}

} // namespace

SessionTab::SessionTab(ScrcpySession* session, Fonts* fonts, QWidget* parent)
    : QWidget(parent)
    , m_session(session)
    , m_sessionColor(theme::kAccent)
{
    m_screenOn = !session->options().turnScreenOff;

    // The buttons in a column left of the video: the video gets the tab's whole height.
    auto* v = new QHBoxLayout(this);
    m_layout = v;
    v->setContentsMargins(0, 0, 0, 0);
    v->setSpacing(0);
    m_toolbar = buildToolbar(fonts);
    v->addWidget(m_toolbar);

    // The overlay shares the view's grid cell, centred on top of it (no reparenting of the view).
    auto* area = new QWidget(this);
    auto* grid = new QGridLayout(area);
    grid->setContentsMargins(0, 0, 0, 0);
    m_view = new VideoView(area);
    m_view->setObjectName(QStringLiteral("videoView"));
    m_view->setFocusPolicy(Qt::StrongFocus);
    m_view->setInputEnabled(false);
    m_view->setCaptureKeyboard(m_capture);
    grid->addWidget(m_view, 0, 0);

    m_overlay = new QFrame(area);
    m_overlay->setObjectName(QStringLiteral("overlay"));
    m_overlay->setStyleSheet(overlayStyle());
    auto* ov = new QVBoxLayout(m_overlay);
    ov->setContentsMargins(22, 16, 22, 16);
    ov->setSpacing(12);
    m_overlayLabel = new QLabel(m_overlay);
    m_overlayLabel->setObjectName(QStringLiteral("overlayLabel"));
    m_overlayLabel->setTextFormat(Qt::PlainText);   // error text from adb and the server
    m_overlayLabel->setAlignment(Qt::AlignCenter);
    m_overlayLabel->setWordWrap(true);
    m_overlayLabel->setMaximumWidth(360);
    if (fonts)
        fonts->reg(m_overlayLabel, QStringLiteral("ui"));
    ov->addWidget(m_overlayLabel);
    auto* buttons = new QHBoxLayout;
    buttons->addStretch(1);
    m_retryButton = new QPushButton(QStringLiteral("Retry"), m_overlay);
    m_retryButton->setObjectName(QStringLiteral("retryButton"));
    m_closeButton = new QPushButton(QStringLiteral("Close"), m_overlay);
    m_closeButton->setObjectName(QStringLiteral("overlayCloseButton"));
    // Like the toolbar's: the view keeps the keyboard. A focused Retry would lose the focus to
    // the next widget of the window when the overlay hides, away from the restarted mirror.
    m_retryButton->setFocusPolicy(Qt::NoFocus);
    m_closeButton->setFocusPolicy(Qt::NoFocus);
    buttons->addWidget(m_retryButton);
    buttons->addWidget(m_closeButton);
    buttons->addStretch(1);
    ov->addLayout(buttons);
    grid->addWidget(m_overlay, 0, 0, Qt::AlignCenter);

    m_fullscreenHint = new QLabel(QStringLiteral("Ctrl+Alt+Esc releases the keyboard, then Esc or F11 leaves full screen"), area);
    m_fullscreenHint->setObjectName(QStringLiteral("fullscreenHint"));
    m_fullscreenHint->setStyleSheet(QStringLiteral("QLabel { color: %1; background: rgba(14, 17, 23, 220); border: 1px solid %2;"
                                                   " border-radius: 6px; padding: 6px 12px; }")
                                        .arg(QLatin1String(theme::kTextPri), QLatin1String(theme::kBorder)));
    m_fullscreenHint->setAttribute(Qt::WA_TransparentForMouseEvents);
    m_fullscreenHint->hide();
    grid->addWidget(m_fullscreenHint, 0, 0, Qt::AlignTop | Qt::AlignHCenter);
    // Stats: a sibling over the view's top-left corner (works on the QPainter fallback too).
    m_stats = new StatsOverlay(session, fonts, area);
    grid->addWidget(m_stats, 0, 0, Qt::AlignTop | Qt::AlignLeft);
    connect(m_statsAction, &QAction::toggled, this, [this](bool on) {
        m_stats->setVisible(on);
        if (on)
            m_stats->raise();
        emit statsToggled(on);
    });
    m_hintTimer = new QTimer(this);
    m_hintTimer->setSingleShot(true);
    m_hintTimer->setInterval(kFullscreenHintMs);
    connect(m_hintTimer, &QTimer::timeout, m_fullscreenHint, &QWidget::hide);
    v->addWidget(area, 1);

    connect(m_retryButton, &QPushButton::clicked, this, &SessionTab::retry);
    connect(m_closeButton, &QPushButton::clicked, this, &SessionTab::closeRequested);

    // Escape leaves full screen; while capture is on the view takes it first (ShortcutOverride).
    m_escape = new QShortcut(QKeySequence(Qt::Key_Escape), this);
    m_escape->setContext(Qt::WidgetWithChildrenShortcut);
    m_escape->setEnabled(false);
    connect(m_escape, &QShortcut::activated, this, [this] { setFullscreen(false); });
    // The one chord the view never captures: gives the keyboard back to the application.
    auto* release = new QShortcut(QKeySequence(Qt::CTRL | Qt::ALT | Qt::Key_Escape), this);
    release->setContext(Qt::WidgetWithChildrenShortcut);
    connect(release, &QShortcut::activated, this, [this] { setCaptureKeyboard(false); });

    wireView();
    connect(session, &ScrcpySession::stateChanged, this, &SessionTab::onStateChanged);
    connect(session, &ScrcpySession::errorOccurred, this, [this](const QString& reason) {
        m_error = reason;
        updateOverlay();
    });
    connect(session, &ScrcpySession::recordingChanged, this, [this] {
        updateRecordUi();
        emit statusChanged(statusText(), statusColor());
    });
    connect(session, &ScrcpySession::recordingFailed, this, [this](const QString& reason) {
        emit log(QStringLiteral("ERROR: recording failed: %1").arg(reason));
        Toast::show(QStringLiteral("Recording failed"), reason, 6000);
        updateRecordUi();
    });
    connect(session, &ScrcpySession::clipboardReceived, this, [](const QString& text) {
        QClipboard* clipboard = QGuiApplication::clipboard();
        if (clipboard->text() != text)   // no echo loop with the device
            clipboard->setText(text);
    });
    m_muteAction->setVisible(session->options().audio);
    if (session->options().audio) {
        m_audio = new AudioOutput(this);
        connect(m_audio, &AudioOutput::log, this, &SessionTab::log);
        connect(session, &ScrcpySession::audioStarted, m_audio, &AudioOutput::start);
        connect(session, &ScrcpySession::audioData, m_audio, &AudioOutput::write);
        connect(session, &ScrcpySession::audioStopped, m_audio, [this](const QString& reason) {
            m_audio->stop();
            if (!reason.isEmpty())
                Toast::show(QStringLiteral("No audio"), reason, 6000);
        });
        connect(m_muteAction, &QAction::toggled, m_audio, &AudioOutput::setMuted);
    }
    session->attachSurface(m_view);
    updateOverlay();
}

SessionTab::~SessionTab()
{
    if (m_session)
        m_session->detachSurface();
}

QAction* SessionTab::addButton(QToolBar* bar, const char* objectName, const QString& text, const QString& tip,
                               bool checkable)
{
    QAction* action = bar->addAction(text);
    action->setToolTip(tip);
    action->setCheckable(checkable);
    if (auto* b = qobject_cast<QToolButton*>(bar->widgetForAction(action))) {
        b->setObjectName(QLatin1String(objectName));
        b->setFocusPolicy(Qt::NoFocus);   // the view keeps the keyboard
        b->setAutoRaise(false);
        b->installEventFilter(this);   // FontChange -> equalizeButtonWidths()
    }
    return action;
}

void SessionTab::equalizeButtonWidths()
{
    if (!m_buttons)
        return;   // still building
    QList<QToolButton*> column;
    int widest = 0;
    for (QAction* a : m_buttons->actions()) {
        if (auto* b = qobject_cast<QToolButton*>(m_buttons->widgetForAction(a))) {
            column << b;
            widest = std::max(widest, b->sizeHint().width());   // the minimum width never changes the hint
        }
    }
    for (QToolButton* b : std::as_const(column))
        b->setMinimumWidth(widest);
}

bool SessionTab::eventFilter(QObject* watched, QEvent* event)
{
    // Queued: the filter runs before the button's own handler drops its cached size hint.
    if (event->type() == QEvent::FontChange && qobject_cast<QToolButton*>(watched) && !m_equalizeQueued) {
        m_equalizeQueued = true;
        QMetaObject::invokeMethod(this, [this] {
            m_equalizeQueued = false;
            equalizeButtonWidths();
        }, Qt::QueuedConnection);
    }
    return QWidget::eventFilter(watched, event);
}

QWidget* SessionTab::buildToolbar(Fonts* fonts)
{
    auto* bar = new QFrame(this);
    bar->setObjectName(QStringLiteral("sessionToolbar"));
    bar->setStyleSheet(toolbarStyle(QStringLiteral("right")));
    bar->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
    auto* h = new QVBoxLayout(bar);
    h->setContentsMargins(6, 8, 6, 8);
    h->setSpacing(5);
    // A vertical column; the buttons that do not fit overflow into the » menu instead of setting
    // the window's minimum height.
    auto* buttons = new QToolBar(bar);
    buttons->setObjectName(QStringLiteral("sessionButtons"));
    buttons->setOrientation(Qt::Vertical);
    buttons->setMovable(false);
    buttons->setFloatable(false);
    buttons->setFocusPolicy(Qt::NoFocus);
    buttons->setToolButtonStyle(Qt::ToolButtonTextOnly);
    m_buttons = buttons;
    h->addWidget(buttons, 1);

    m_detachAction = addButton(buttons, "detachButton", kDetachText, kDetachTip);   // first: never behind »
    QAction* home = addButton(buttons, "homeButton", QStringLiteral("Home"), QStringLiteral("Home"));
    QAction* back = addButton(buttons, "backButton", QStringLiteral("Back"), QStringLiteral("Back"));
    QAction* recents = addButton(buttons, "recentsButton", QStringLiteral("Recents"), QStringLiteral("Recent apps"));
    QAction* power = addButton(buttons, "powerButton", QStringLiteral("Power"), QStringLiteral("Power key"));
    m_screenAction = addButton(buttons, "screenButton", QStringLiteral("Screen"),
                               QStringLiteral("Device screen on/off (mirroring continues)"), true);
    m_screenAction->setChecked(m_screenOn);
    // Vol + above Vol −, like the phone's volume slider.
    QAction* volUp = addButton(buttons, "volumeUpButton", QStringLiteral("Vol +"), QStringLiteral("Volume up"));
    QAction* volDown = addButton(buttons, "volumeDownButton", QStringLiteral("Vol −"), QStringLiteral("Volume down"));
    QAction* rotate = addButton(buttons, "rotateButton", QStringLiteral("Rotate"), QStringLiteral("Rotate the device"));
    QAction* shot = addButton(buttons, "screenshotButton", QStringLiteral("Shot"), QStringLiteral("Save the current frame as PNG"));
    m_recordAction = addButton(buttons, "recordButton", kRecordIdleText,
                               QStringLiteral("Record the video to a .mkv or .mp4 file (a new file after each reconnect)"), true);
    m_captureAction = addButton(buttons, "captureButton", QStringLiteral("Keys"),
                                QStringLiteral("Send every key, application shortcuts included, to the device while the "
                                               "video has focus (Ctrl+Alt+Esc turns it off)"),
                                true);
    m_captureAction->setChecked(m_capture);
    m_fullscreenAction = addButton(buttons, "fullscreenButton", QStringLiteral("Full"),
                                   QStringLiteral("Full screen (F11 or Esc to leave while key capture is off)"));
    m_statsAction = addButton(buttons, "statsButton", QStringLiteral("Stats"),
                              QStringLiteral("Show resolution, fps, bitrate and skipped frames over the video"), true);
    m_muteAction = addButton(buttons, "muteButton", QStringLiteral("Mute"),
                             QStringLiteral("Mute this device's sound on the PC"), true);
    for (QToolButton* ext : buttons->findChildren<QToolButton*>(QStringLiteral("qt_toolbar_ext_button"))) {
        ext->setFocusPolicy(Qt::NoFocus);   // the » button: the view keeps the keyboard too
        ext->setIcon(overflowIcon());
        ext->setToolTip(QStringLiteral("More buttons"));
    }
    // Under the buttons, elided to the column's width (updateRecordUi): the file name never widens it.
    m_recordLabel = new QLabel(bar);
    m_recordLabel->setObjectName(QStringLiteral("recordLabel"));
    m_recordLabel->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    m_recordLabel->setAlignment(Qt::AlignHCenter);
    m_recordLabel->setVisible(false);
    h->addWidget(m_recordLabel);

    if (fonts) {
        for (QToolButton* b : bar->findChildren<QToolButton*>())
            fonts->reg(b, QStringLiteral("label_sm"));
        fonts->reg(m_recordLabel, QStringLiteral("label_sm"));
    }
    equalizeButtonWidths();

    connect(home, &QAction::triggered, this, [this] { sendKeyPress(proto::akey::Home); });
    connect(back, &QAction::triggered, this, [this] { sendKeyPress(proto::akey::Back); });
    connect(recents, &QAction::triggered, this, [this] { sendKeyPress(proto::akey::AppSwitch); });
    connect(power, &QAction::triggered, this, [this] { sendKeyPress(proto::akey::Power); });
    connect(m_screenAction, &QAction::toggled, this, [this](bool on) {
        m_screenOn = on;
        if (m_session)
            m_session->setDisplayPower(on);
    });
    connect(volDown, &QAction::triggered, this, [this] { sendKeyPress(proto::akey::VolumeDown); });
    connect(volUp, &QAction::triggered, this, [this] { sendKeyPress(proto::akey::VolumeUp); });
    connect(rotate, &QAction::triggered, this, [this] {
        if (m_session)
            m_session->sendControl(proto::rotateDevice());
    });
    connect(shot, &QAction::triggered, this, &SessionTab::saveScreenshot);
    connect(m_recordAction, &QAction::triggered, this, &SessionTab::toggleRecording);
    connect(m_captureAction, &QAction::toggled, this, &SessionTab::setCaptureKeyboard);
    connect(m_fullscreenAction, &QAction::triggered, this, [this] { setFullscreen(!m_fullscreen); });
    connect(m_detachAction, &QAction::triggered, this, [this] {
        if (m_floating)
            emit dockRequested();
        else
            emit detachRequested();
    });
    return bar;
}

void SessionTab::wireView()
{
    // Positions arrive in frame pixels with the frame size they belong to (RENDER §3.2 rule 2).
    connect(m_view, &VideoView::touch, this,
            [this](MotionAction action, quint64 pointerId, QPoint pos, QSize frameSize, float pressure,
                   qint32 actionButton, qint32 buttons) {
                if (!m_session)
                    return;
                const bool move = action == MotionAction::Move;
                m_session->sendControl(proto::injectTouch(action, pointerId, pos, frameSize, pressure, actionButton, buttons),
                                       move, move ? pointerId + 1 : 0);
            });
    connect(m_view, &VideoView::scroll, this, [this](QPoint pos, QSize frameSize, float hscroll, float vscroll) {
        if (m_session)   // droppable, never coalesced: merging would lose notches
            m_session->sendControl(proto::injectScroll(pos, frameSize, hscroll / kScrollNotchFraction,
                                                       vscroll / kScrollNotchFraction, 0),
                                   true);
    });
    connect(m_view, &VideoView::key, this, [this](KeyAction action, qint32 keycode, qint32 metaState, quint32 repeat) {
        if (m_session)
            m_session->sendControl(proto::injectKeycode(action, keycode, repeat, metaState));
    });
    connect(m_view, &VideoView::hidKey, this, [this](quint8 usage, bool down) {
        if (m_session)
            m_session->sendHidKey(usage, down);
    });
    connect(m_view, &VideoView::text, this, [this](const QString& text) {
        if (m_session)
            m_session->sendControl(proto::injectText(text));
    });
    connect(m_view, &VideoView::backOrScreenOn, this, [this](KeyAction action) {
        if (m_session)
            m_session->sendControl(proto::backOrScreenOn(action));
    });
    connect(m_view, &VideoView::homeKey, this, [this](KeyAction action) {
        if (m_session)
            m_session->sendControl(proto::injectKeycode(action, proto::akey::Home, 0, 0));
    });
    connect(m_view, &VideoView::appSwitchKey, this, [this](KeyAction action) {
        if (m_session)
            m_session->sendControl(proto::injectKeycode(action, proto::akey::AppSwitch, 0, 0));
    });
    connect(m_view, &VideoView::notificationPanel, this, [this] {
        if (m_session)
            m_session->sendControl(proto::expandNotificationPanel());
    });
    connect(m_view, &VideoView::pasteRequested, this, [this](const QString& text) {
        if (m_session)
            m_session->sendClipboardAndPaste(text);
    });
    connect(m_view, &VideoView::focusGained, this, [this] { m_view->setCaptureKeyboard(m_capture); });
}

void SessionTab::sendKeyPress(qint32 keycode)
{
    if (!m_session)
        return;
    m_session->sendControl(proto::injectKeycode(KeyAction::Down, keycode, 0, 0));
    m_session->sendControl(proto::injectKeycode(KeyAction::Up, keycode, 0, 0));
}

void SessionTab::setFullscreen(bool on)
{
    if (on == m_fullscreen)
        return;
    m_fullscreen = on;
    m_toolbar->setVisible(!on);
    m_escape->setEnabled(on);
    // Only a tab on screen takes the keyboard: F11 sets every docked tab, and a hidden one taking
    // the focus would send what the user types to its device instead of the visible one's.
    if (on && m_view->isVisible())
        m_view->setFocus(Qt::OtherFocusReason);
    if (on && m_capture) {   // F11 and Escape go to the device now: say how to get out
        m_fullscreenHint->show();
        m_fullscreenHint->raise();
        m_hintTimer->start();
    } else {
        m_hintTimer->stop();
        m_fullscreenHint->hide();
    }
    emit fullscreenRequested(on);
}

void SessionTab::setCaptureKeyboard(bool on)
{
    m_capture = on;
    m_view->setCaptureKeyboard(on);
    const QSignalBlocker block(m_captureAction);
    m_captureAction->setChecked(on);
}

void SessionTab::setFloating(bool on)
{
    m_floating = on;
    m_detachAction->setText(on ? kDockText : kDetachText);
    m_detachAction->setToolTip(on ? kDockTip : kDetachTip);
}

void SessionTab::setPane(Pane pane)
{
    if (pane == m_pane)
        return;
    const bool wasRight = m_pane == Pane::Right;
    const bool right = pane == Pane::Right;
    m_pane = pane;
    if (right != wasRight) {
        m_layout->setDirection(right ? QBoxLayout::RightToLeft : QBoxLayout::LeftToRight);
        m_toolbar->setStyleSheet(toolbarStyle(right ? QStringLiteral("left") : QStringLiteral("right")));
    }
    m_view->setVideoAlignment(pane == Pane::Single ? Qt::AlignHCenter : right ? Qt::AlignLeft : Qt::AlignRight);
}

void SessionTab::setSessionColor(const QColor& color)
{
    m_sessionColor = color;
    if (m_session && m_session->state() == State::Streaming)
        emit statusChanged(statusText(), statusColor());
}

void SessionTab::setScreenshotDir(const QString& dir)
{
    m_screenshotDir = dir;
}

void SessionTab::setScreenshotPathPicker(std::function<QString(const QString& suggested)> picker)
{
    m_screenshotPicker = std::move(picker);
}

QString SessionTab::statusText() const
{
    const QString serial = m_session ? m_session->serial() : QString();
    switch (m_session ? m_session->state() : State::Stopped) {
    case State::Idle:
    case State::Deploying:
    case State::Connecting:
        if (m_session && m_session->attempt() > 0)
            break;
        return QStringLiteral("connecting → %1").arg(serial);
    case State::Streaming:
        if (m_session->isRecording())
            return QStringLiteral("connected → %1 · REC %2").arg(serial, QFileInfo(m_session->recordingPath()).fileName());
        return QStringLiteral("connected → %1").arg(serial);
    case State::Reconnecting: break;
    case State::Stopping: return QStringLiteral("disconnecting → %1").arg(serial);
    case State::Stopped:
        return m_error.isEmpty() ? QStringLiteral("stopped → %1").arg(serial)
                                 : QStringLiteral("error → %1: %2").arg(serial, m_error);
    }
    return QStringLiteral("reconnecting → %1 (attempt %2/%3)")
        .arg(serial)
        .arg(m_session->attempt())
        .arg(ScrcpySession::kMaxReconnectAttempts);
}

QColor SessionTab::statusColor() const
{
    switch (m_session ? m_session->state() : State::Stopped) {
    case State::Streaming: return m_sessionColor;
    case State::Reconnecting: return QColor(theme::kWarn);
    case State::Stopped: return QColor(m_error.isEmpty() ? theme::kMuted : theme::kWarn);
    case State::Stopping: return QColor(theme::kMuted);
    default: return m_session && m_session->attempt() > 0 ? QColor(theme::kWarn) : QColor(theme::kTextSec);
    }
}

void SessionTab::onStateChanged(ScrcpySession::State state)
{
    if (state == State::Deploying && m_session && m_session->attempt() == 0)
        m_error.clear();   // a fresh start (Retry)
    if (state == State::Streaming && m_session) {
        // Each connection applies options.turnScreenOff again; the toggle follows.
        m_screenOn = !m_session->options().turnScreenOff;
        const QSignalBlocker block(m_screenAction);
        m_screenAction->setChecked(m_screenOn);
    }
    if (m_audio && state != State::Streaming && state != State::Connecting)
        m_audio->stop();   // the connection is gone: its audioStopped() may never arrive
    m_view->setHidKeyboard(m_session && m_session->usesHidKeyboard());
    m_view->setInputEnabled(state == State::Streaming && m_session && !m_session->options().viewOnly);
    if (state == State::Streaming && m_session && m_session->usesHidKeyboard()) {
        // The device keyboard is new with every connection and starts with the locks off.
        for (quint8 usage : hostLockKeysOn()) {
            m_session->sendHidKey(usage, true);
            m_session->sendHidKey(usage, false);
        }
    }
    updateOverlay();
    emit statusChanged(statusText(), statusColor());
}

void SessionTab::setShowStats(bool on)
{
    {
        const QSignalBlocker block(m_statsAction);
        m_statsAction->setChecked(on);
    }
    m_stats->setVisible(on);
    if (on)
        m_stats->raise();
}

AudioOutput* SessionTab::audioOutput() const
{
    return m_audio;
}

bool SessionTab::showStats() const
{
    return m_statsAction->isChecked();
}

void SessionTab::updateRecordUi()
{
    const bool on = m_session && m_session->isRecording();
    {
        const QSignalBlocker block(m_recordAction);
        m_recordAction->setChecked(on);
    }
    m_recordAction->setText(on ? kRecordActiveText : kRecordIdleText);
    m_recordAction->setToolTip(on ? QStringLiteral("Recording to %1 — click to stop")
                                        .arg(QDir::toNativeSeparators(m_session->recordingPath()))
                                  : QStringLiteral("Record the video to a .mkv or .mp4 file (a new file after each reconnect)"));
    const QString name = on ? QFileInfo(m_session->recordingPath()).fileName() : QString();
    const int width = std::max(m_buttons->width(), m_buttons->sizeHint().width());
    m_recordLabel->setText(on ? m_recordLabel->fontMetrics().elidedText(QStringLiteral("REC %1").arg(name), Qt::ElideMiddle, width)
                              : QString());
    m_recordLabel->setToolTip(name);
    m_recordLabel->setVisible(on);
}

void SessionTab::updateOverlay()
{
    const State state = m_session ? m_session->state() : State::Stopped;
    const int attempt = m_session ? m_session->attempt() : 0;
    const QString reconnecting = QStringLiteral("Reconnecting (attempt %1/%2)…").arg(attempt).arg(ScrcpySession::kMaxReconnectAttempts);
    QString text;
    switch (state) {
    case State::Idle: text = QStringLiteral("Starting…"); break;
    case State::Deploying: text = attempt > 0 ? reconnecting : QStringLiteral("Deploying…"); break;
    case State::Connecting: text = attempt > 0 ? reconnecting : QStringLiteral("Connecting…"); break;
    case State::Streaming: break;
    case State::Reconnecting: text = reconnecting; break;
    case State::Stopping: text = QStringLiteral("Stopping…"); break;
    case State::Stopped:
        text = m_error.isEmpty() ? QStringLiteral("Stopped") : QStringLiteral("Error: %1").arg(m_error);
        break;
    }
    m_overlayLabel->setText(text);
    const bool stopped = state == State::Stopped;
    m_retryButton->setVisible(stopped);
    m_closeButton->setVisible(stopped);
    m_overlay->setVisible(state != State::Streaming);
}

void SessionTab::setRetryHandler(std::function<void()> handler)
{
    m_retryHandler = std::move(handler);
}

void SessionTab::retry()
{
    if (m_retryHandler)
        m_retryHandler();
    else if (m_session)
        m_session->start();   // from Stopped; Deploying clears the error
}

void SessionTab::setRecordDir(const QString& dir)
{
    m_recordDir = dir;
}

void SessionTab::setRecordPathPicker(std::function<QString(const QString& suggested)> picker)
{
    m_recordPicker = std::move(picker);
}

void SessionTab::toggleRecording()
{
    if (!m_session) {
        updateRecordUi();
        return;
    }
    if (m_session->isRecording()) {
        m_session->stopRecording();   // recordingChanged(false) updates the button
        updateRecordUi();
        emit recordingStoppedByUser();
        return;
    }
    const QString dir = m_recordDir.isEmpty() ? QStandardPaths::writableLocation(QStandardPaths::MoviesLocation) : m_recordDir;
    const QString suggested = Recorder::suggestedName(dir, m_session->serial(), Recorder::Container::Mkv);
    const QPointer<SessionTab> self(this);   // the tab can be closed while the dialog is open
    const QString path = m_recordPicker
        ? m_recordPicker(suggested)
        : QFileDialog::getSaveFileName(this, QStringLiteral("Record to…"), suggested,
                                       QStringLiteral("Matroska video (*.mkv);;MP4 video (*.mp4)"));
    if (!self)
        return;
    if (!path.isEmpty() && m_session)   // the session may have gone while the dialog was open
        m_session->startRecording(path, Recorder::containerForPath(path));
    updateRecordUi();   // cancelled or refused: the button is not left checked
    emit statusChanged(statusText(), statusColor());
}

void SessionTab::saveScreenshot()
{
    const VideoFrame frame = m_view->lastFrame();
    if (!frame.isValid()) {
        emit log(QStringLiteral("No video yet — nothing to save."));
        return;
    }
    const QString serial = m_session ? m_session->serial() : QStringLiteral("device");
    const QString stamp = QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd_HH-mm-ss"));
    const QString name = QStringLiteral("screenshot-%1-%2.png").arg(QString(serial).replace(QLatin1Char(':'), QLatin1Char('-')), stamp);
    const QString dir = m_screenshotDir.isEmpty() ? QStandardPaths::writableLocation(QStandardPaths::PicturesLocation)
                                                  : m_screenshotDir;
    const QString suggested = QDir(dir).filePath(name);
    const QPointer<SessionTab> self(this);   // the tab can be closed while the dialog is open
    const QString path = m_screenshotPicker
        ? m_screenshotPicker(suggested)
        : QFileDialog::getSaveFileName(this, QStringLiteral("Save screenshot to…"), suggested, QStringLiteral("PNG image (*.png)"));
    if (!self || path.isEmpty())
        return;
    const QImage image = Decoder::toImage(frame);
    if (image.isNull() || !image.save(path, "PNG")) {
        emit log(QStringLiteral("ERROR: could not save the screenshot to %1").arg(QDir::toNativeSeparators(path)));
        return;
    }
    emit log(QStringLiteral("Screenshot saved → %1  (%2×%3)")
                 .arg(QDir::toNativeSeparators(path))
                 .arg(image.width())
                 .arg(image.height()));
    Toast::show(QStringLiteral("Screenshot saved"), QDir::toNativeSeparators(path));
}

} // namespace sp::ui
