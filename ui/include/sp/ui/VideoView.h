#pragma once

#include "sp/IVideoSurface.h"
#include "sp/VideoFrame.h"
#include "sp/protocol/Constants.h"
#include "sp/ui/FrameMapper.h"

#include <QHash>
#include <QImage>
#include <QOpenGLBuffer>
#include <QOpenGLWidget>

#include <array>
#include <memory>

class QOpenGLShaderProgram;
class QOpenGLVertexArrayObject;

namespace sp::ui {

// Shows one device's decoded YUV420P video, letterboxed, and turns mouse/keyboard input into
// scrcpy-level events in frame pixels (RENDER §1.2, §3.2-§3.4, §5.3-§5.4).
//
// Rendering: three single-channel textures + a BT.709 limited-range shader, GLSL 330 core or
// 120 chosen from the context's profile. When OpenGL is unavailable (no platform support, e.g.
// the offscreen QPA, or a failed context/shader) it paints with QPainter instead, logged once.
class VideoView : public QOpenGLWidget, public sp::IVideoSurface {
    Q_OBJECT

public:
    explicit VideoView(QWidget* parent = nullptr);
    ~VideoView() override;

    // IVideoSurface (GUI thread)
    void present(const VideoFrame& frame) override;   // incomplete frames are ignored
    QSize presentedFrameSize() const override;
    QRect displayedVideoRect() const override;

    void setInputEnabled(bool enabled);
    void setCursorHidden(bool hidden);
    // Horizontal place of the video in a wider view: AlignHCenter (default), AlignLeft or AlignRight.
    void setVideoAlignment(Qt::Alignment alignment);
    // Capture: accept ShortcutOverride for every key except Ctrl+Alt+Escape, so application
    // shortcuts reach the device instead (RENDER §5.3).
    void setCaptureKeyboard(bool capture);
    // UHID keyboard: keys leave as hidKey() (physical key, no text, no auto-repeat: the device
    // repeats and applies its own layout) instead of key()/text(). Ctrl+V stays pasteRequested().
    void setHidKeyboard(bool hid);

    bool hasFrame() const;
    VideoFrame lastFrame() const;   // for screenshots

signals:
    // All positions in FRAME pixels; frameSize = presentedFrameSize() at the time (RENDER §3.2 rule 2).
    void touch(sp::proto::MotionAction action, quint64 pointerId, QPoint pos, QSize frameSize, float pressure,
               qint32 actionButton, qint32 buttons);
    // hscroll/vscroll are in wheel notches (1.0 = one detent; + = away from the user / right). The
    // consumer must divide by 16 before proto::injectScroll (ControlMessage.h fixed-point contract).
    void scroll(QPoint pos, QSize frameSize, float hscroll, float vscroll);
    void key(sp::proto::KeyAction action, qint32 keycode, qint32 metaState, quint32 repeat);
    void text(const QString& text);
    void hidKey(quint8 usage, bool down);   // HID keyboard usage (sp/input/HidKeyboard.h)
    void backOrScreenOn(sp::proto::KeyAction action);   // right button
    void homeKey(sp::proto::KeyAction action);          // middle button
    void appSwitchKey(sp::proto::KeyAction action);     // X1
    void notificationPanel();                           // X2
    void pasteRequested(const QString& hostClipboardText);   // Ctrl+V (not Ctrl+Shift+V): SessionTab sends SET_CLIPBOARD, then the key
    void focusGained();

protected:
    void initializeGL() override;
    void paintGL() override;
    void paintEvent(QPaintEvent* e) override;
    void resizeEvent(QResizeEvent* e) override;
    void showEvent(QShowEvent* e) override;
    bool event(QEvent* e) override;
    // Unsupported platform only: QOpenGLWidget sends QPainter to its GL paint device, while the
    // plain-widget fallback needs the backing store.
    QPaintDevice* redirected(QPoint* offset) const override;

    // Mouse: left = finger (kPointerGenericFinger); Ctrl/Shift+left adds kPointerVirtualFinger at
    // the mirrored point (PROTO §G.4); press in the black bars is ignored, move/release with the
    // button held is clamped; no hover; wheel -> scroll in notches.
    void mousePressEvent(QMouseEvent* e) override;
    void mouseMoveEvent(QMouseEvent* e) override;
    void mouseReleaseEvent(QMouseEvent* e) override;
    void wheelEvent(QWheelEvent* e) override;
    void keyPressEvent(QKeyEvent* e) override;
    void keyReleaseEvent(QKeyEvent* e) override;
    void focusInEvent(QFocusEvent* e) override;
    void focusOutEvent(QFocusEvent* e) override;
    bool focusNextPrevChild(bool) override { return false; }   // Tab goes to the device

private:
    FrameMapper mapper() const;
    QPoint mirrored(QPoint framePos) const;
    void emitFinger(sp::proto::MotionAction action, QPoint framePos);
    void liftFinger();   // Up for an active finger (and virtual finger) at its last position
    void releaseHeldKeys();
    void syncHidModifiers(Qt::KeyboardModifiers mods);   // modifiers pressed or released while another widget had the focus
    void releaseHid(quint32 identity);                   // Up for that entry of m_heldHid, if it is there
    void emitButtonKey(Qt::MouseButton button, sp::proto::KeyAction action);   // right/middle/X1 -> system key
    void releaseHeldButtons();   // Up for every right/middle/X1 button whose Down was sent
    void useFallback(const char* reason);
    void checkContextCreation();
    void paintFallback(QPaintDevice* device);   // black + converted frame in the letterbox rect
    void uploadTextures();
    void releaseGl();

    VideoFrame m_frame;

    // Input state
    bool m_inputEnabled = true;
    Qt::Alignment m_videoAlignment = Qt::AlignHCenter;
    bool m_captureKeyboard = false;
    bool m_fingerDown = false;
    bool m_virtualFinger = false;
    bool m_invertX = false, m_invertY = false;
    QPoint m_lastFingerPos;
    quint32 m_repeat = 0;
    QHash<quint32, qint32> m_heldKeys;   // scan code (or Qt key) -> keycode whose Down was sent
    bool m_hidKeyboard = false;
    QHash<quint32, quint8> m_heldHid;    // scan code (or Qt key) -> HID usage whose Down was sent
    quint64 m_hidCtrlTime = 0;           // event timestamp of the last left Ctrl press (Windows AltGr)
    Qt::MouseButtons m_heldButtons;      // right/middle/X1 whose Down was sent

    // QPainter fallback. Unsupported = no GL at construction, or no context can be created at all:
    // plain QWidget dispatch and painting. Failed = valid context but no YUV shader (GLES, build
    // failure): stays on the QOpenGLWidget path and draws with QPainter inside paintGL.
    bool m_glUnsupported = false;
    bool m_glFailed = false;
    bool m_contextChecked = false;
    QImage m_fallbackImage;
    bool m_fallbackImageStale = true;

    // OpenGL (GUI thread, only inside initializeGL/paintGL and context teardown)
    std::unique_ptr<QOpenGLShaderProgram> m_program;
    std::unique_ptr<QOpenGLVertexArrayObject> m_vao;
    QOpenGLBuffer m_vbo;
    std::array<unsigned int, 3> m_textures{};
    QSize m_textureSize;
    bool m_coreProfile = false;
    bool m_texturesStale = true;
};

} // namespace sp::ui
