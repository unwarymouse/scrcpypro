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
    // Capture: accept ShortcutOverride for every key except Ctrl+Alt+Escape, so application
    // shortcuts reach the device instead (RENDER §5.3).
    void setCaptureKeyboard(bool capture);

    bool hasFrame() const;
    VideoFrame lastFrame() const;   // for screenshots

signals:
    // All positions in FRAME pixels; frameSize = presentedFrameSize() at the time (RENDER §3.2 rule 2).
    void touch(sp::proto::MotionAction action, quint64 pointerId, QPoint pos, QSize frameSize, float pressure,
               qint32 actionButton, qint32 buttons);
    void scroll(QPoint pos, QSize frameSize, float hscroll, float vscroll);
    void key(sp::proto::KeyAction action, qint32 keycode, qint32 metaState, quint32 repeat);
    void text(const QString& text);
    void backOrScreenOn(sp::proto::KeyAction action);   // right button
    void homeKey(sp::proto::KeyAction action);          // middle button
    void appSwitchKey(sp::proto::KeyAction action);     // X1
    void notificationPanel();                           // X2
    void pasteRequested(const QString& hostClipboardText);   // Ctrl+V: SessionTab sends SET_CLIPBOARD, then the key
    void focusGained();

protected:
    void initializeGL() override;
    void paintGL() override;
    void paintEvent(QPaintEvent* e) override;
    void resizeEvent(QResizeEvent* e) override;
    void showEvent(QShowEvent* e) override;
    bool event(QEvent* e) override;
    // QOpenGLWidget sends QPainter to its GL paint device; the fallback needs the backing store.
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
    void releaseHeldKeys();
    void useFallback(const char* reason);
    void paintFallback();
    void uploadTextures();
    void releaseGl();

    VideoFrame m_frame;

    // Input state
    bool m_inputEnabled = true;
    bool m_captureKeyboard = false;
    bool m_fingerDown = false;
    bool m_virtualFinger = false;
    bool m_invertX = false, m_invertY = false;
    QPoint m_lastFingerPos;
    quint32 m_repeat = 0;
    QHash<quint32, qint32> m_heldKeys;   // scan code (or Qt key) -> keycode whose Down was sent

    // QPainter fallback
    bool m_glFailed = false;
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
