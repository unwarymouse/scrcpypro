#include "sp/ui/VideoView.h"

#include "sp/ui/HidKeyMap.h"
#include "sp/ui/KeyMap.h"
#include "sp/ui/YuvToRgb.h"

#include <QClipboard>
#include <QGuiApplication>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QOpenGLContext>
#include <QOpenGLFunctions>
#include <QOpenGLPaintDevice>
#include <QOpenGLShaderProgram>
#include <QOpenGLVertexArrayObject>
#include <QPainter>
#include <QWheelEvent>

#include <atomic>
#include <utility>

// The shaders live in a static library's qrc; an unreferenced resource object would be dropped
// by the linker, so register it explicitly. Q_INIT_RESOURCE must be used outside any namespace.
static void initUiResources()
{
    Q_INIT_RESOURCE(ui);
}

// Desktop GL enums that the GL 1.1 / ES 2 headers may lack.
#ifndef GL_R8
#define GL_R8 0x8229
#endif
#ifndef GL_RED
#define GL_RED 0x1903
#endif
#ifndef GL_LUMINANCE
#define GL_LUMINANCE 0x1909
#endif
#ifndef GL_UNPACK_ROW_LENGTH
#define GL_UNPACK_ROW_LENGTH 0x0CF2
#endif
#ifndef GL_CLAMP_TO_EDGE
#define GL_CLAMP_TO_EDGE 0x812F
#endif

namespace sp::ui {

using namespace sp::proto;

namespace {

constexpr double kAngleDeltaPerNotch = 120.0;   // QWheelEvent::angleDelta per wheel detent (RENDER §3.3)
constexpr double kPixelDeltaPerNotch = 60.0;    // touchpad pixelDelta; Qt's default wheel step is 3 lines x 20 px

// Full-viewport triangle strip: x, y, u, v (v flipped: texture row 0 is the top of the picture).
constexpr GLfloat kQuad[] = {
    -1.f, -1.f, 0.f, 1.f,
     1.f, -1.f, 1.f, 1.f,
    -1.f,  1.f, 0.f, 0.f,
     1.f,  1.f, 1.f, 0.f,
};

// QOpenGLWidget's constructor warns "QOpenGLWidget is not supported on this platform." when the
// platform has no OpenGL (e.g. the offscreen QPA), before any subclass code runs. This filter is
// installed only around that base constructor: it swallows exactly that message and records it,
// which doubles as the support check because it is Qt's own capability test.
constexpr char kUnsupportedMessage[] = "QOpenGLWidget is not supported on this platform.";
// Atomics: a worker thread may log while the filter is installed.
std::atomic<QtMessageHandler> g_previousHandler{nullptr};
std::atomic<bool> g_unsupportedSeen{false};

void unsupportedFilter(QtMsgType type, const QMessageLogContext& context, const QString& message)
{
    if (type == QtWarningMsg && message == QLatin1String(kUnsupportedMessage)) {
        g_unsupportedSeen = true;
        return;
    }
    if (const QtMessageHandler previous = g_previousHandler.load())   // null only in the install window
        previous(type, context, message);
}

QWidget* beginSupportProbe(QWidget* parent)
{
    g_unsupportedSeen = false;
    g_previousHandler.store(qInstallMessageHandler(unsupportedFilter));
    return parent;
}

bool endSupportProbe()   // true when OpenGL widgets are unsupported on this platform
{
    qInstallMessageHandler(g_previousHandler.exchange(nullptr));
    return g_unsupportedSeen.load();
}

} // namespace

VideoView::VideoView(QWidget* parent)
    : QOpenGLWidget(beginSupportProbe(parent))
{
    if (endSupportProbe()) {
        m_glUnsupported = true;
        useFallback("OpenGL is not supported on this platform");
    }
    initUiResources();
    setFocusPolicy(Qt::StrongFocus);
    setContextMenuPolicy(Qt::NoContextMenu);   // right button is BACK
    setMouseTracking(false);                   // no hover events
}

VideoView::~VideoView()
{
    if (QOpenGLContext* ctx = context()) {
        disconnect(ctx, nullptr, this, nullptr);
        if (isValid()) {
            makeCurrent();
            releaseGl();
            doneCurrent();
        }
    }
}

// ---- IVideoSurface ---------------------------------------------------------------------------

void VideoView::present(const VideoFrame& frame)
{
    if (!isCompleteYuv420(frame))
        return;
    m_frame = frame;
    m_texturesStale = true;
    m_fallbackImageStale = true;
    update();
}

QSize VideoView::presentedFrameSize() const
{
    return hasFrame() ? m_frame.size() : QSize(0, 0);
}

QRect VideoView::displayedVideoRect() const
{
    return mapper().videoRect().toRect();
}

bool VideoView::hasFrame() const
{
    return m_frame.isValid();
}

VideoFrame VideoView::lastFrame() const
{
    return m_frame;
}

// ---- settings --------------------------------------------------------------------------------

void VideoView::setInputEnabled(bool enabled)
{
    if (!enabled) {   // finish what the device has seen start, so nothing stays pressed
        liftFinger();
        releaseHeldKeys();
        releaseHeldButtons();
    }
    m_inputEnabled = enabled;
}

void VideoView::setHidKeyboard(bool hid)
{
    if (hid == m_hidKeyboard)
        return;
    releaseHeldKeys();   // in the mode they were pressed in
    m_hidKeyboard = hid;
}

void VideoView::setVideoAlignment(Qt::Alignment alignment)
{
    if (alignment == m_videoAlignment)
        return;
    m_videoAlignment = alignment;
    update();
}

void VideoView::setCursorHidden(bool hidden)
{
    if (hidden)
        setCursor(Qt::BlankCursor);
    else
        unsetCursor();
}

void VideoView::setCaptureKeyboard(bool capture)
{
    m_captureKeyboard = capture;
}

// ---- events ----------------------------------------------------------------------------------

bool VideoView::event(QEvent* e)
{
    if (e->type() == QEvent::ShortcutOverride && m_captureKeyboard && m_inputEnabled) {
        const auto* k = static_cast<QKeyEvent*>(e);
        constexpr Qt::KeyboardModifiers chord = Qt::ControlModifier | Qt::AltModifier;
        const bool releaseChord = k->key() == Qt::Key_Escape && (k->modifiers() & chord) == chord;
        if (!releaseChord) {   // accepted override = delivered as a normal key press
            e->accept();
            return true;
        }
    }
    // Without OpenGL, QOpenGLWidget's own handlers would try (and loudly fail) to create a
    // context on Show/Resize/Paint; plain QWidget dispatch still reaches our overrides.
    return m_glUnsupported ? QWidget::event(e) : QOpenGLWidget::event(e);
}

QPaintDevice* VideoView::redirected(QPoint* offset) const
{
    return m_glUnsupported ? QWidget::redirected(offset) : QOpenGLWidget::redirected(offset);
}

void VideoView::resizeEvent(QResizeEvent* e)
{
    if (m_glUnsupported)
        QWidget::resizeEvent(e);
    else
        QOpenGLWidget::resizeEvent(e);
}

void VideoView::showEvent(QShowEvent* e)
{
    if (hasFrame())
        present(m_frame);   // a tab coming back must not show a stale or black picture
    QOpenGLWidget::showEvent(e);
}

void VideoView::paintEvent(QPaintEvent* e)
{
    if (m_glUnsupported) {
        paintFallback(this);   // plain widget: QPainter goes to the backing store (see redirected())
        return;
    }
    QOpenGLWidget::paintEvent(e);   // initializeGL once, then paintGL (which also draws the runtime fallback)
    if (!isValid() && !m_contextChecked && isVisible() && !size().isEmpty())
        checkContextCreation();
}

// !isValid() after a paint can be transient (e.g. a view added to an already-shown window), so
// one sample proves nothing. Decide by actually attempting a context with the same format, once.
void VideoView::checkContextCreation()
{
    m_contextChecked = true;
    QOpenGLContext probe;
    probe.setFormat(format());
    if (probe.create())
        return;
    // No context at all: best effort is plain widget painting (QOpenGLWidget can never paint).
    m_glUnsupported = true;
    useFallback("could not create an OpenGL context");
    update();
}

void VideoView::focusInEvent(QFocusEvent* e)
{
    emit focusGained();
    QOpenGLWidget::focusInEvent(e);
}

void VideoView::focusOutEvent(QFocusEvent* e)
{
    // Their physical releases may go to another window now (Alt+Tab with a button down).
    liftFinger();
    releaseHeldKeys();
    releaseHeldButtons();
    QOpenGLWidget::focusOutEvent(e);
}

// ---- mouse -----------------------------------------------------------------------------------

void VideoView::mousePressEvent(QMouseEvent* e)
{
    if (!m_inputEnabled) {
        e->ignore();
        return;
    }
    switch (e->button()) {
    case Qt::LeftButton: {
        if (m_fingerDown)
            break;
        const std::optional<QPoint> p = mapper().toFrame(e->position(), false);
        if (!p)
            break;   // press in the black bars (or no frame yet) is ignored
        const bool ctrl = e->modifiers().testFlag(Qt::ControlModifier);
        const bool shift = e->modifiers().testFlag(Qt::ShiftModifier);
        m_fingerDown = true;
        m_virtualFinger = ctrl || shift;   // pinch/rotate (Ctrl) or tilt (Shift) second finger
        m_invertX = ctrl != shift;
        m_invertY = ctrl;
        emitFinger(MotionAction::Down, *p);
        break;
    }
    case Qt::RightButton:
    case Qt::MiddleButton:
    case Qt::BackButton:   // X1
        m_heldButtons |= e->button();
        emitButtonKey(e->button(), KeyAction::Down);
        break;
    case Qt::ForwardButton: emit notificationPanel(); break;          // X2
    default: e->ignore(); return;
    }
    e->accept();
}

void VideoView::mouseMoveEvent(QMouseEvent* e)
{
    if (!m_inputEnabled || !m_fingerDown) {
        e->ignore();
        return;
    }
    if (const std::optional<QPoint> p = mapper().toFrame(e->position(), true))
        emitFinger(MotionAction::Move, *p);
    e->accept();
}

void VideoView::mouseReleaseEvent(QMouseEvent* e)
{
    if (!m_inputEnabled) {
        e->ignore();
        return;
    }
    switch (e->button()) {
    case Qt::LeftButton:
        if (m_fingerDown)
            emitFinger(MotionAction::Up, mapper().toFrame(e->position(), true).value_or(m_lastFingerPos));
        break;
    case Qt::RightButton:
    case Qt::MiddleButton:
    case Qt::BackButton:
        if (m_heldButtons.testFlag(e->button())) {   // its Up already went out if input was disabled
            m_heldButtons &= ~Qt::MouseButtons(e->button());
            emitButtonKey(e->button(), KeyAction::Up);
        }
        break;
    case Qt::ForwardButton: break;
    default: e->ignore(); return;
    }
    e->accept();
}

void VideoView::wheelEvent(QWheelEvent* e)
{
    const std::optional<QPoint> p = m_inputEnabled ? mapper().toFrame(e->position(), false) : std::nullopt;
    if (!p) {
        e->ignore();
        return;
    }
    // On X11 pixelDelta is the driver's own unit (15 or 120 for one detent of a plain wheel).
    static const bool pixelsUnreliable = QGuiApplication::platformName() == QLatin1String("xcb");
    const bool usePixels = !pixelsUnreliable && !e->pixelDelta().isNull();
    const QPointF notches = usePixels ? QPointF(e->pixelDelta()) / kPixelDeltaPerNotch
                                      : QPointF(e->angleDelta()) / kAngleDeltaPerNotch;
    // Qt's horizontal delta is positive to the LEFT (QWheelEvent::inverted()); hscroll is positive
    // to the right (Android AXIS_HSCROLL, scrcpy's SDL x). Vertical: both away from the user.
    emit scroll(*p, presentedFrameSize(), float(-notches.x()), float(notches.y()));
    e->accept();
}

// Generic finger, plus the virtual finger at the mirrored point while one is active
// (scrcpy input_manager.c: pressure 1 / 0 on up; the virtual finger has no buttons).
void VideoView::emitFinger(MotionAction action, QPoint framePos)
{
    const QSize frameSize = presentedFrameSize();
    const bool up = action == MotionAction::Up;
    const float pressure = up ? 0.0f : 1.0f;
    const qint32 actionButton = action == MotionAction::Move ? 0 : kButtonPrimary;
    const qint32 buttons = up ? 0 : kButtonPrimary;
    const bool virtualFinger = m_virtualFinger;
    m_lastFingerPos = framePos;
    if (up) {
        m_fingerDown = false;
        m_virtualFinger = false;
    }
    emit touch(action, kPointerGenericFinger, framePos, frameSize, pressure, actionButton, buttons);
    if (virtualFinger)
        emit touch(action, kPointerVirtualFinger, mirrored(framePos), frameSize, pressure, 0, 0);
}

void VideoView::liftFinger()
{
    if (m_fingerDown)
        emitFinger(MotionAction::Up, m_lastFingerPos);
}

// Ctrl: both axes (pinch/rotate); Shift: x only; Ctrl+Shift: y only.
QPoint VideoView::mirrored(QPoint framePos) const
{
    const QSize f = presentedFrameSize();
    return {m_invertX ? f.width() - framePos.x() : framePos.x(), m_invertY ? f.height() - framePos.y() : framePos.y()};
}

FrameMapper VideoView::mapper() const
{
    return FrameMapper{presentedFrameSize(), QSizeF(size()), m_videoAlignment};
}

// ---- keyboard --------------------------------------------------------------------------------

namespace {

// Identity of a physical key for pairing Up with Down: the scan code when the platform gives
// one (Shift+5 may report a different Qt key on release), else the Qt key.
quint32 keyIdentity(const QKeyEvent* e)
{
    return e->nativeScanCode() ? e->nativeScanCode() : (quint32(e->key()) | 0x80000000u);
}

constexpr quint8 kHidLeftCtrl = 0xE0, kHidLeftShift = 0xE1, kHidLeftAlt = 0xE2, kHidLeftMeta = 0xE3;
constexpr quint8 kHidRightShift = 0xE5, kHidRightAlt = 0xE6, kHidRightMeta = 0xE7;
constexpr quint8 kHidRightOffset = 4;   // left modifier usage -> right one

// m_heldHid identity of a left modifier pressed by syncHidModifiers(): neither a scan code nor a Qt key.
quint32 syncedIdentity(quint8 leftUsage)
{
    return 0x40000000u | leftUsage;
}

} // namespace

void VideoView::keyPressEvent(QKeyEvent* e)
{
    if (!m_inputEnabled) {
        e->ignore();
        return;
    }
    const Qt::KeyboardModifiers mods = e->modifiers();
    constexpr Qt::KeyboardModifiers chordMods = Qt::ControlModifier | Qt::AltModifier | Qt::ShiftModifier;
    if (e->key() == Qt::Key_V && (mods & chordMods) == Qt::ControlModifier) {   // Ctrl+Shift+V is a normal key
        // Host clipboard goes to the device first; SessionTab then forwards the key.
        if (!e->isAutoRepeat())
            emit pasteRequested(QGuiApplication::clipboard()->text());
        return;
    }
    if (m_hidKeyboard) {
        const quint8 usage = hidUsage(e);
        if (usage == 0) {
            e->ignore();
            return;
        }
        if (!e->isAutoRepeat()) {   // the device repeats a held key itself
            if (usage < kHidLeftCtrl)
                syncHidModifiers(mods);
#ifdef Q_OS_WIN
            // Windows sends AltGr as a left Ctrl and a right Alt at the same moment. On the device
            // Ctrl+AltGr is another combination, which types nothing: take that Ctrl back.
            constexpr quint64 kAltGrCtrlMs = 5;
            if (usage == kHidLeftCtrl)
                m_hidCtrlTime = e->timestamp();
            else if (usage == kHidRightAlt && e->timestamp() - m_hidCtrlTime <= kAltGrCtrlMs)
                releaseHid(m_heldHid.key(kHidLeftCtrl));
#endif
            m_heldHid.insert(keyIdentity(e), usage);
            emit hidKey(usage, true);
        }
        return;
    }
    const KeyMapping m = mapKey(e->key(), mods, e->text());
    if (m.isTextKey) {
        emit text(e->text());
        return;
    }
    if (m.keycode == 0) {
        e->ignore();   // unmapped: let the parent (e.g. SessionTab shortcuts) see it
        return;
    }
    m_repeat = e->isAutoRepeat() ? m_repeat + 1 : 0;
    m_heldKeys.insert(keyIdentity(e), m.keycode);
    emit key(KeyAction::Down, m.keycode, metaState(mods, hostCapsLockOn()), m_repeat);
}

void VideoView::keyReleaseEvent(QKeyEvent* e)
{
    if (!m_inputEnabled || e->isAutoRepeat()) {
        e->ignore();
        return;
    }
    if (m_hidKeyboard) {
        const quint8 usage = hidUsage(e);
        if (usage >= kHidLeftCtrl && usage <= kHidRightMeta)
            releaseHid(syncedIdentity(quint8(usage & ~kHidRightOffset)));
#ifdef Q_OS_WIN
        // With both Shift keys down, Windows reports only the last release: it stands for both.
        if (usage == kHidLeftShift || usage == kHidRightShift)
            for (quint32 identity : m_heldHid.keys(quint8(usage ^ kHidRightOffset)))
                releaseHid(identity);
#endif
    }
    if (m_heldHid.contains(keyIdentity(e))) {
        releaseHid(keyIdentity(e));
        return;
    }
    const auto it = m_heldKeys.constFind(keyIdentity(e));
    if (it == m_heldKeys.cend()) {   // text key, paste, or released after focus loss
        e->ignore();
        return;
    }
    const qint32 keycode = it.value();
    m_heldKeys.erase(it);
    emit key(KeyAction::Up, keycode, metaState(e->modifiers(), hostCapsLockOn()), 0);
}

void VideoView::emitButtonKey(Qt::MouseButton button, KeyAction action)
{
    switch (button) {
    case Qt::RightButton: emit backOrScreenOn(action); break;
    case Qt::MiddleButton: emit homeKey(action); break;
    case Qt::BackButton: emit appSwitchKey(action); break;
    default: break;
    }
}

void VideoView::releaseHeldButtons()
{
    const Qt::MouseButtons held = m_heldButtons;
    m_heldButtons = Qt::NoButton;
    for (Qt::MouseButton b : {Qt::RightButton, Qt::MiddleButton, Qt::BackButton})
        if (held.testFlag(b))
            emitButtonKey(b, KeyAction::Up);
}

void VideoView::releaseHid(quint32 identity)
{
    const auto it = m_heldHid.constFind(identity);
    if (it == m_heldHid.cend())
        return;
    const quint8 usage = it.value();
    m_heldHid.erase(it);
    emit hidKey(usage, false);
}

// The device applies the modifiers it has seen pressed. One that was already down when the view
// got the focus (Ctrl+Tab to this tab, then C) sent no press here, so it is pressed now; it goes
// up with its physical release, or here when that release went elsewhere.
void VideoView::syncHidModifiers(Qt::KeyboardModifiers mods)
{
    constexpr std::pair<Qt::KeyboardModifier, quint8> modifiers[] = {{Qt::ControlModifier, kHidLeftCtrl},
                                                                     {Qt::ShiftModifier, kHidLeftShift},
                                                                     {Qt::AltModifier, kHidLeftAlt},
                                                                     {Qt::MetaModifier, kHidLeftMeta}};
    for (const auto& [modifier, left] : modifiers) {
        if (!mods.testFlag(modifier)) {
            releaseHid(syncedIdentity(left));
            continue;
        }
        const QList<quint8> held = m_heldHid.values();
        if (held.contains(left) || held.contains(quint8(left + kHidRightOffset)))
            continue;
        if (left == kHidLeftCtrl && held.contains(kHidRightAlt))
            continue;   // the Ctrl of a Windows AltGr
        m_heldHid.insert(syncedIdentity(left), left);
        emit hidKey(left, true);
    }
}

void VideoView::releaseHeldKeys()
{
    const QList<qint32> held = m_heldKeys.values();
    m_heldKeys.clear();
    for (qint32 keycode : held)
        emit key(KeyAction::Up, keycode, 0, 0);
    const QList<quint8> heldHid = m_heldHid.values();
    m_heldHid.clear();
    for (quint8 usage : heldHid)
        emit hidKey(usage, false);
}

// ---- QPainter fallback -----------------------------------------------------------------------

void VideoView::useFallback(const char* reason)
{
    m_glFailed = true;
    static bool logged = false;   // once per process: many tabs must not repeat it
    if (!logged) {
        logged = true;
        qInfo("VideoView: %s; painting video with QPainter", reason);
    }
}

void VideoView::paintFallback(QPaintDevice* device)
{
    QPainter p(device);
    p.fillRect(QRectF(QPointF(0, 0), QSizeF(size())), Qt::black);
    if (!hasFrame())
        return;
    if (m_fallbackImageStale) {
        m_fallbackImage = yuv420ToImage(m_frame);
        m_fallbackImageStale = false;
    }
    p.setRenderHint(QPainter::SmoothPixmapTransform);
    p.drawImage(mapper().videoRect(), m_fallbackImage);
}

// ---- OpenGL (GUI thread, context current) ----------------------------------------------------

void VideoView::initializeGL()
{
    m_glFailed = false;   // a recreated context (reparenting) gets a fresh attempt
    QOpenGLContext* ctx = context();
    if (ctx->isOpenGLES()) {
        useFallback("OpenGL ES is not supported by the YUV shaders");
        return;
    }
    connect(ctx, &QOpenGLContext::aboutToBeDestroyed, this, [this] {   // reparenting recreates the context
        makeCurrent();
        releaseGl();
        doneCurrent();
    });

    m_coreProfile = ctx->format().profile() == QSurfaceFormat::CoreProfile;
    const QString base = m_coreProfile ? QStringLiteral(":/sp/shaders/yuv") : QStringLiteral(":/sp/shaders/yuv_120");
    m_program = std::make_unique<QOpenGLShaderProgram>();
    m_program->bindAttributeLocation("aPos", 0);
    m_program->bindAttributeLocation("aTex", 1);
    // Test hook: SP_VIDEOVIEW_FORCE_GL_FAIL=1 takes the shader-failure path without compiling.
    const bool forceFail = qEnvironmentVariableIntValue("SP_VIDEOVIEW_FORCE_GL_FAIL") == 1;
    if (forceFail || !m_program->addShaderFromSourceFile(QOpenGLShader::Vertex, base + QStringLiteral(".vert"))
        || !m_program->addShaderFromSourceFile(QOpenGLShader::Fragment, base + QStringLiteral(".frag"))
        || !m_program->link()) {
        releaseGl();
        useFallback(forceFail ? "YUV shader failure forced by SP_VIDEOVIEW_FORCE_GL_FAIL"
                              : "the YUV shader failed to build");
        return;
    }
    m_program->bind();
    m_program->setUniformValue("texY", 0);
    m_program->setUniformValue("texU", 1);
    m_program->setUniformValue("texV", 2);
    m_program->release();

    m_vao = std::make_unique<QOpenGLVertexArrayObject>();
    m_vao->create();   // required by core profiles; may be unavailable (and unneeded) on GL 2.1
    m_vbo.create();
    m_vbo.bind();
    m_vbo.allocate(kQuad, int(sizeof kQuad));
    m_vbo.release();

    QOpenGLFunctions* f = ctx->functions();
    f->glGenTextures(3, m_textures.data());
    for (GLuint tex : m_textures) {
        f->glBindTexture(GL_TEXTURE_2D, tex);
        f->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        f->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        f->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        f->glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    }
    f->glBindTexture(GL_TEXTURE_2D, 0);
    m_textureSize = QSize();
    m_texturesStale = true;
}

void VideoView::paintGL()
{
    if (m_glFailed) {
        // Valid context, no YUV shader: QPainter on the GL paint engine. An explicit paint device
        // targets the widget's bound FBO; QPainter(this) would follow QWidget::grab()'s redirection
        // into the grab pixmap, which the (then black) FBO is composited over.
        const qreal dpr = devicePixelRatioF();
        QOpenGLPaintDevice device((QSizeF(size()) * dpr).toSize());
        device.setDevicePixelRatio(dpr);
        paintFallback(&device);
        return;
    }
    if (!m_program)
        return;
    QOpenGLFunctions* f = context()->functions();
    f->glClearColor(0.f, 0.f, 0.f, 1.f);
    f->glClear(GL_COLOR_BUFFER_BIT);
    if (!hasFrame())
        return;
    if (m_texturesStale)
        uploadTextures();

    // Viewport = letterbox rect in framebuffer pixels (GL origin is bottom-left).
    const qreal dpr = devicePixelRatioF();
    const QRectF r = mapper().videoRect();
    f->glViewport(qRound(r.x() * dpr), qRound((height() - r.bottom()) * dpr), qRound(r.width() * dpr),
                  qRound(r.height() * dpr));

    m_program->bind();
    const YuvCoefficients k = yuvCoefficients(m_frame);   // the frame's matrix and range
    m_program->setUniformValue("yuvY", k.yScale, k.yOffset);
    m_program->setUniformValue("yuvC", k.rv, k.gu, k.gv, k.bu);
    for (int i = 0; i < 3; ++i) {
        f->glActiveTexture(GL_TEXTURE0 + i);
        f->glBindTexture(GL_TEXTURE_2D, m_textures[i]);
    }
    QOpenGLVertexArrayObject::Binder vaoBinder(m_vao.get());
    m_vbo.bind();
    f->glEnableVertexAttribArray(0);
    f->glEnableVertexAttribArray(1);
    f->glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(GLfloat), nullptr);
    f->glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 4 * sizeof(GLfloat),
                             reinterpret_cast<const void*>(2 * sizeof(GLfloat)));
    f->glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    m_vbo.release();
    f->glActiveTexture(GL_TEXTURE0);
    m_program->release();
}

// One single-channel texture per plane; chroma is (w+1)/2 x (h+1)/2. ROW_LENGTH = stride works
// because one texel is one byte. Textures are reallocated only when the frame size changes.
void VideoView::uploadTextures()
{
    QOpenGLFunctions* f = context()->functions();
    const QSize size = m_frame.size();
    const bool reallocate = size != m_textureSize;
    const GLint internalFormat = m_coreProfile ? GL_R8 : GL_LUMINANCE;
    const GLenum format = m_coreProfile ? GL_RED : GL_LUMINANCE;
    f->glPixelStorei(GL_UNPACK_ALIGNMENT, 1);
    for (int i = 0; i < 3; ++i) {
        const int w = i == 0 ? size.width() : (size.width() + 1) / 2;
        const int h = i == 0 ? size.height() : (size.height() + 1) / 2;
        f->glBindTexture(GL_TEXTURE_2D, m_textures[i]);
        if (reallocate)
            f->glTexImage2D(GL_TEXTURE_2D, 0, internalFormat, w, h, 0, format, GL_UNSIGNED_BYTE, nullptr);
        f->glPixelStorei(GL_UNPACK_ROW_LENGTH, m_frame.strides[i]);
        f->glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, w, h, format, GL_UNSIGNED_BYTE, m_frame.planes[i].constData());
    }
    f->glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    f->glPixelStorei(GL_UNPACK_ALIGNMENT, 4);   // back to the GL default for other GL users (QPainter)
    f->glBindTexture(GL_TEXTURE_2D, 0);
    m_textureSize = size;
    m_texturesStale = false;
}

void VideoView::releaseGl()
{
    if (QOpenGLContext* ctx = QOpenGLContext::currentContext(); ctx && m_textures[0])
        ctx->functions()->glDeleteTextures(3, m_textures.data());
    m_textures = {};
    m_vbo.destroy();
    m_vao.reset();
    m_program.reset();
    m_textureSize = QSize();
    m_texturesStale = true;
}

} // namespace sp::ui
