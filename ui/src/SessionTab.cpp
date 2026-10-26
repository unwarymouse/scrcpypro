#include "sp/ui/SessionTab.h"

#include "sp/protocol/Constants.h"
#include "sp/protocol/ControlMessage.h"
#include "sp/video/Decoder.h"
#include "sp/video/Recorder.h"
#include "sp/ui/Fonts.h"
#include "sp/ui/StatsOverlay.h"
#include "sp/ui/Theme.h"
#include "sp/ui/Toast.h"
#include "sp/ui/VideoView.h"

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

namespace sp::ui {

using proto::KeyAction;
using proto::MotionAction;
using State = ScrcpySession::State;

namespace {

constexpr float kScrollNotchFraction = 16.0f;   // one wheel notch = 1/16 (ControlMessage.h)
constexpr int kFullscreenHintMs = 4000;
constexpr int kRecordLabelMaxWidth = 220;   // a long file name must not widen the toolbar
constexpr const char* kRecordRed = "#da3633";
const QString kRecordIdleText = QStringLiteral("Record");
const QString kRecordActiveText = QStringLiteral("\u23FA REC");
const QString kDetachText = QStringLiteral("\u21F1 Detach");
const QString kDockText = QStringLiteral("\u21F2 Dock");
const QString kDetachTip = QStringLiteral("Move this device into its own window (or double-click its tab)");
const QString kDockTip = QStringLiteral("Put this device back into a tab of the main window (or close this window)");

QString toolbarStyle()
{
    return QStringLiteral(
               "QFrame#sessionToolbar { background: %1; border-bottom: 1px solid %2; }"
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
             QLatin1String(kRecordRed));
}

// The toolbar's » button: the style's own arrow is dark on the dark theme. 12 px wide, the
// style's toolbar extension extent, so it is drawn unscaled.
QIcon overflowIcon()
{
    QPixmap pm(12, 18);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    p.setRenderHint(QPainter::TextAntialiasing);
    QFont font = p.font();
    font.setPixelSize(16);
    font.setBold(true);
    p.setFont(font);
    p.setPen(QColor(theme::kTextPri));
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

    auto* v = new QVBoxLayout(this);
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
    buttons->addWidget(m_retryButton);
    buttons->addWidget(m_closeButton);
    buttons->addStretch(1);
    ov->addLayout(buttons);
    grid->addWidget(m_overlay, 0, 0, Qt::AlignCenter);

    m_fullscreenHint = new QLabel(QStringLiteral("Ctrl+Alt+Esc releases the keyboard; F11 leaves fullscreen"), area);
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
    connect(m_statsButton, &QToolButton::toggled, this, [this](bool on) {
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
    session->attachSurface(m_view);
    updateOverlay();
}

SessionTab::~SessionTab()
{
    if (m_session)
        m_session->detachSurface();
}

QToolButton* SessionTab::addButton(QToolBar* bar, const char* objectName, const QString& text, const QString& tip)
{
    auto* b = new QToolButton(bar);
    b->setObjectName(QLatin1String(objectName));
    b->setText(text);
    b->setToolTip(tip);
    b->setFocusPolicy(Qt::NoFocus);   // the view keeps the keyboard
    b->setAutoRaise(false);
    bar->addWidget(b);
    return b;
}

QWidget* SessionTab::buildToolbar(Fonts* fonts)
{
    auto* bar = new QFrame(this);
    bar->setObjectName(QStringLiteral("sessionToolbar"));
    bar->setStyleSheet(toolbarStyle());
    auto* h = new QHBoxLayout(bar);
    h->setContentsMargins(8, 5, 8, 5);
    h->setSpacing(5);
    // The buttons overflow behind » instead of setting the window's minimum width.
    auto* buttons = new QToolBar(bar);
    buttons->setObjectName(QStringLiteral("sessionButtons"));
    buttons->setMovable(false);
    buttons->setFloatable(false);
    buttons->setFocusPolicy(Qt::NoFocus);
    h->addWidget(buttons, 1);

    QToolButton* home = addButton(buttons, "homeButton", QStringLiteral("Home"), QStringLiteral("Home"));
    QToolButton* back = addButton(buttons, "backButton", QStringLiteral("Back"), QStringLiteral("Back"));
    QToolButton* recents = addButton(buttons, "recentsButton", QStringLiteral("Recents"), QStringLiteral("Recent apps"));
    QToolButton* power = addButton(buttons, "powerButton", QStringLiteral("Power"), QStringLiteral("Power key"));
    m_screenButton = addButton(buttons, "screenButton", QStringLiteral("Screen"),
                               QStringLiteral("Device screen on/off (mirroring continues)"));
    m_screenButton->setCheckable(true);
    m_screenButton->setChecked(m_screenOn);
    QToolButton* volDown = addButton(buttons, "volumeDownButton", QStringLiteral("Vol −"), QStringLiteral("Volume down"));
    QToolButton* volUp = addButton(buttons, "volumeUpButton", QStringLiteral("Vol +"), QStringLiteral("Volume up"));
    QToolButton* rotate = addButton(buttons, "rotateButton", QStringLiteral("Rotate"), QStringLiteral("Rotate the device"));
    QToolButton* shot = addButton(buttons, "screenshotButton", QStringLiteral("Shot"),
                                  QStringLiteral("Save the current frame as PNG"));
    m_recordButton = addButton(buttons, "recordButton", kRecordIdleText,
                               QStringLiteral("Record the video to a .mkv or .mp4 file (a new file after each reconnect)"));
    m_recordButton->setCheckable(true);
    m_captureButton = addButton(buttons, "captureButton", QStringLiteral("Keys"),
                                QStringLiteral("Send every key, application shortcuts included, to the device while the "
                                               "video has focus (Ctrl+Alt+Esc turns it off)"));
    m_captureButton->setCheckable(true);
    m_captureButton->setChecked(m_capture);
    m_fullscreenButton = addButton(buttons, "fullscreenButton", QStringLiteral("Full"),
                                   QStringLiteral("Full screen (F11 or Esc to leave while key capture is off)"));
    m_statsButton = addButton(buttons, "statsButton", QStringLiteral("Stats"),
                              QStringLiteral("Show resolution, fps, bitrate and skipped frames over the video"));
    m_statsButton->setCheckable(true);
    m_detachButton = addButton(buttons, "detachButton", kDetachText, kDetachTip);
    for (QToolButton* ext : buttons->findChildren<QToolButton*>(QStringLiteral("qt_toolbar_ext_button"))) {
        ext->setFocusPolicy(Qt::NoFocus);   // the » button: the view keeps the keyboard too
        ext->setIcon(overflowIcon());
        ext->setToolTip(QStringLiteral("More buttons"));
    }
    m_recordLabel = new QLabel(bar);
    m_recordLabel->setObjectName(QStringLiteral("recordLabel"));
    m_recordLabel->setMaximumWidth(kRecordLabelMaxWidth);
    m_recordLabel->setVisible(false);
    h->addWidget(m_recordLabel);

    if (fonts) {
        for (QToolButton* b : bar->findChildren<QToolButton*>())
            fonts->reg(b, QStringLiteral("label_sm"));
        fonts->reg(m_recordLabel, QStringLiteral("label_sm"));
    }

    connect(home, &QToolButton::clicked, this, [this] { sendKeyPress(proto::akey::Home); });
    connect(back, &QToolButton::clicked, this, [this] { sendKeyPress(proto::akey::Back); });
    connect(recents, &QToolButton::clicked, this, [this] { sendKeyPress(proto::akey::AppSwitch); });
    connect(power, &QToolButton::clicked, this, [this] { sendKeyPress(proto::akey::Power); });
    connect(m_screenButton, &QToolButton::toggled, this, [this](bool on) {
        m_screenOn = on;
        if (m_session)
            m_session->setDisplayPower(on);
    });
    connect(volDown, &QToolButton::clicked, this, [this] { sendKeyPress(proto::akey::VolumeDown); });
    connect(volUp, &QToolButton::clicked, this, [this] { sendKeyPress(proto::akey::VolumeUp); });
    connect(rotate, &QToolButton::clicked, this, [this] {
        if (m_session)
            m_session->sendControl(proto::rotateDevice());
    });
    connect(shot, &QToolButton::clicked, this, &SessionTab::saveScreenshot);
    connect(m_recordButton, &QToolButton::clicked, this, &SessionTab::toggleRecording);
    connect(m_captureButton, &QToolButton::toggled, this, &SessionTab::setCaptureKeyboard);
    connect(m_fullscreenButton, &QToolButton::clicked, this, [this] { setFullscreen(!m_fullscreen); });
    connect(m_detachButton, &QToolButton::clicked, this, [this] {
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
    if (on)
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
    const QSignalBlocker block(m_captureButton);
    m_captureButton->setChecked(on);
}

void SessionTab::setFloating(bool on)
{
    m_floating = on;
    m_detachButton->setText(on ? kDockText : kDetachText);
    m_detachButton->setToolTip(on ? kDockTip : kDetachTip);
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
        const QSignalBlocker block(m_screenButton);
        m_screenButton->setChecked(m_screenOn);
    }
    m_view->setInputEnabled(state == State::Streaming && m_session && !m_session->options().viewOnly);
    updateOverlay();
    emit statusChanged(statusText(), statusColor());
}

void SessionTab::setShowStats(bool on)
{
    {
        const QSignalBlocker block(m_statsButton);
        m_statsButton->setChecked(on);
    }
    m_stats->setVisible(on);
    if (on)
        m_stats->raise();
}

bool SessionTab::showStats() const
{
    return m_statsButton->isChecked();
}

void SessionTab::updateRecordUi()
{
    const bool on = m_session && m_session->isRecording();
    {
        const QSignalBlocker block(m_recordButton);
        m_recordButton->setChecked(on);
    }
    m_recordButton->setText(on ? kRecordActiveText : kRecordIdleText);
    m_recordButton->setToolTip(on ? QStringLiteral("Recording to %1 — click to stop")
                                        .arg(QDir::toNativeSeparators(m_session->recordingPath()))
                                  : QStringLiteral("Record the video to a .mkv or .mp4 file (a new file after each reconnect)"));
    m_recordLabel->setText(on ? QStringLiteral("REC %1").arg(QFileInfo(m_session->recordingPath()).fileName()) : QString());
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
        return;
    }
    const QString dir = m_recordDir.isEmpty() ? QStandardPaths::writableLocation(QStandardPaths::MoviesLocation) : m_recordDir;
    const QString suggested = Recorder::suggestedName(dir, m_session->serial(), Recorder::Container::Mkv);
    const QString path = m_recordPicker
        ? m_recordPicker(suggested)
        : QFileDialog::getSaveFileName(this, QStringLiteral("Record to…"), suggested,
                                       QStringLiteral("Matroska video (*.mkv);;MP4 video (*.mp4)"));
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
    const QString path = m_screenshotPicker
        ? m_screenshotPicker(suggested)
        : QFileDialog::getSaveFileName(this, QStringLiteral("Save screenshot to…"), suggested, QStringLiteral("PNG image (*.png)"));
    if (path.isEmpty())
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
