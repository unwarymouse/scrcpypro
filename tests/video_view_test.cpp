#include "sp/VideoFrame.h"
#include "sp/protocol/Constants.h"
#include "sp/ui/FrameMapper.h"
#include "sp/ui/HidKeyMap.h"
#include "sp/ui/KeyMap.h"
#include "sp/ui/VideoView.h"
#include "sp/ui/YuvToRgb.h"

#include <QApplication>
#include <QFile>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QWheelEvent>
#include <QtTest>

using namespace sp;
using namespace sp::proto;
using namespace sp::ui;

namespace {

// A YUV420P frame with constant planes; `pad` extra bytes per row exercise strides > width.
VideoFrame makeFrame(int w, int h, uchar y = 16, uchar u = 128, uchar v = 128, int pad = 0)
{
    VideoFrame f;
    f.width = w;
    f.height = h;
    const int cw = (w + 1) / 2, ch = (h + 1) / 2;
    f.strides = {w + pad, cw + pad, cw + pad};
    f.planes[0] = QByteArray(f.strides[0] * h, char(y));
    f.planes[1] = QByteArray(f.strides[1] * ch, char(u));
    f.planes[2] = QByteArray(f.strides[2] * ch, char(v));
    return f;
}

void sendMouse(QWidget* w, QEvent::Type type, QPoint pos, Qt::MouseButton button, Qt::MouseButtons buttons,
               Qt::KeyboardModifiers mods = Qt::NoModifier)
{
    QMouseEvent e(type, QPointF(pos), QPointF(w->mapToGlobal(pos)), button, buttons, mods);
    QApplication::sendEvent(w, &e);
}

bool near(QRgb c, int r, int g, int b, int tol = 3)
{
    return qAbs(qRed(c) - r) <= tol && qAbs(qGreen(c) - g) <= tol && qAbs(qBlue(c) - b) <= tol;
}

} // namespace

class VideoViewTest : public QObject
{
    Q_OBJECT

    std::unique_ptr<VideoView> m_view;

    // Touch signal argument accessors.
    static MotionAction action(const QList<QVariant>& a) { return a.at(0).value<MotionAction>(); }
    static quint64 pointer(const QList<QVariant>& a) { return a.at(1).value<quint64>(); }
    static QPoint pos(const QList<QVariant>& a) { return a.at(2).toPoint(); }
    static QSize size(const QList<QVariant>& a) { return a.at(3).toSize(); }

    using HidEvents = QList<QPair<int, bool>>;
    static HidEvents hidEvents(const QSignalSpy& spy)
    {
        HidEvents events;
        for (const QList<QVariant>& a : spy)
            events.append({a.at(0).toInt(), a.at(1).toBool()});
        return events;
    }
    void sendKey(QEvent::Type type, Qt::Key key, Qt::KeyboardModifiers mods, quint32 scanCode = 0, quint64 timestamp = 0)
    {
        QKeyEvent e(type, key, mods, scanCode, 0, 0);
        e.setTimestamp(timestamp);
        QCoreApplication::sendEvent(m_view.get(), &e);
    }

private slots:
    void init()
    {
        // Pristine output: no Qt warnings at all (in particular no "Failed to create context" spam).
        QTest::failOnWarning(QRegularExpression(QStringLiteral(".*")));
    }

    void cleanup() { m_view.reset(); }

    // ---- FrameMapper -------------------------------------------------------------------------

    void letterbox_wide_widget()
    {
        const FrameMapper m{QSize(1080, 2400), QSizeF(1000, 1000)};
        QCOMPARE(m.videoRect(), QRectF(275, 0, 450, 1000));
    }

    void letterbox_tall_widget()
    {
        const FrameMapper m{QSize(2400, 1080), QSizeF(1000, 1000)};
        QCOMPARE(m.videoRect(), QRectF(0, 275, 1000, 450));
    }

    void aligned_to_an_edge()
    {
        const FrameMapper left{QSize(1080, 2400), QSizeF(1000, 1000), Qt::AlignLeft};
        QCOMPARE(left.videoRect(), QRectF(0, 0, 450, 1000));
        QCOMPARE(left.toFrame(QPointF(225, 500), false), std::optional<QPoint>(QPoint(540, 1200)));
        QVERIFY(!left.toFrame(QPointF(451, 500), false).has_value());
        const FrameMapper right{QSize(1080, 2400), QSizeF(1000, 1000), Qt::AlignRight};
        QCOMPARE(right.videoRect(), QRectF(550, 0, 450, 1000));
        QCOMPARE(right.toFrame(QPointF(775, 500), false), std::optional<QPoint>(QPoint(540, 1200)));
        QVERIFY(!right.toFrame(QPointF(549, 500), false).has_value());
        // Bars above and below only: the alignment changes nothing.
        const FrameMapper tall{QSize(2400, 1080), QSizeF(1000, 1000), Qt::AlignRight};
        QCOMPARE(tall.videoRect(), QRectF(0, 275, 1000, 450));
    }

    void to_frame_center()
    {
        const FrameMapper m{QSize(1080, 2400), QSizeF(1000, 1000)};
        QCOMPARE(m.toFrame(QPointF(500, 500), false), std::optional<QPoint>(QPoint(540, 1200)));
    }

    void outside_without_clamp_nullopt()
    {
        const FrameMapper m{QSize(1080, 2400), QSizeF(1000, 1000)};
        QVERIFY(!m.toFrame(QPointF(10, 500), false).has_value());     // left black bar
        QVERIFY(!m.toFrame(QPointF(990, 500), false).has_value());    // right black bar
        QVERIFY(!m.toFrame(QPointF(500, -1), false).has_value());     // above the widget
        QVERIFY(!m.toFrame(QPointF(725, 500), false).has_value());    // exactly the right edge (exclusive)
    }

    void outside_with_clamp_edge()
    {
        const FrameMapper m{QSize(1080, 2400), QSizeF(1000, 1000)};
        QCOMPARE(m.toFrame(QPointF(10, 500), true), std::optional<QPoint>(QPoint(0, 1200)));
        QCOMPARE(m.toFrame(QPointF(990, -5), true), std::optional<QPoint>(QPoint(1079, 0)));
        QCOMPARE(m.toFrame(QPointF(500, 2000), true), std::optional<QPoint>(QPoint(540, 2399)));
    }

    void empty_sizes_nullopt()
    {
        const FrameMapper noFrame{QSize(), QSizeF(1000, 1000)};
        const FrameMapper zeroWidget{QSize(1080, 2400), QSizeF(0, 0)};
        const FrameMapper nullWidget{QSize(1080, 2400), QSizeF()};
        QVERIFY(noFrame.videoRect().isEmpty());
        QVERIFY(zeroWidget.videoRect().isEmpty());
        QVERIFY(!noFrame.toFrame(QPointF(500, 500), true).has_value());
        QVERIFY(!zeroWidget.toFrame(QPointF(0, 0), true).has_value());
        QVERIFY(!nullWidget.toFrame(QPointF(0, 0), true).has_value());
    }

    // ---- KeyMap ------------------------------------------------------------------------------

    void enter_backspace_arrows()
    {
        const auto raw = [](int key) { return mapKey(key, Qt::NoModifier, QString()); };
        QCOMPARE(raw(Qt::Key_Return).keycode, akey::Enter);
        QCOMPARE(raw(Qt::Key_Enter).keycode, akey::NumpadEnter);
        QCOMPARE(raw(Qt::Key_Backspace).keycode, akey::Del);
        QCOMPARE(raw(Qt::Key_Delete).keycode, akey::ForwardDel);
        QCOMPARE(raw(Qt::Key_Escape).keycode, akey::Escape);
        QCOMPARE(raw(Qt::Key_Tab).keycode, akey::Tab);
        QCOMPARE(raw(Qt::Key_Left).keycode, akey::DpadLeft);
        QCOMPARE(raw(Qt::Key_Up).keycode, akey::DpadUp);
        QCOMPARE(raw(Qt::Key_Right).keycode, akey::DpadRight);
        QCOMPARE(raw(Qt::Key_Down).keycode, akey::DpadDown);
        QCOMPARE(raw(Qt::Key_Home).keycode, akey::MoveHome);
        QCOMPARE(raw(Qt::Key_End).keycode, akey::MoveEnd);
        QCOMPARE(raw(Qt::Key_PageUp).keycode, akey::PageUp);
        QCOMPARE(raw(Qt::Key_PageDown).keycode, akey::PageDown);
        QCOMPARE(raw(Qt::Key_Shift).keycode, akey::ShiftLeft);
        QCOMPARE(raw(Qt::Key_Control).keycode, akey::CtrlLeft);
        QVERIFY(!raw(Qt::Key_Return).isTextKey);
        // Enter carries "\r" as text but must still be a raw key.
        QCOMPARE(mapKey(Qt::Key_Return, Qt::NoModifier, QStringLiteral("\r")).keycode, akey::Enter);
        QVERIFY(!mapKey(Qt::Key_Return, Qt::NoModifier, QStringLiteral("\r")).isTextKey);
    }

    void letters_raw()
    {
        const KeyMapping a = mapKey(Qt::Key_A, Qt::NoModifier, QStringLiteral("a"));
        QCOMPARE(a.keycode, akey::A);
        QVERIFY(!a.isTextKey);
        QCOMPARE(mapKey(Qt::Key_Z, Qt::ShiftModifier, QStringLiteral("Z")).keycode, akey::A + 25);
        QVERIFY(!mapKey(Qt::Key_Z, Qt::ShiftModifier, QStringLiteral("Z")).isTextKey);
        QCOMPARE(mapKey(Qt::Key_Space, Qt::NoModifier, QStringLiteral(" ")).keycode, akey::Space);
        QVERIFY(!mapKey(Qt::Key_Space, Qt::NoModifier, QStringLiteral(" ")).isTextKey);
    }

    // Dead circumflex, then E: Qt reports Key_E with the composed text.
    void composed_letter_is_text()
    {
        const QString composed(QChar(0x00EA));
        QVERIFY(mapKey(Qt::Key_E, Qt::NoModifier, composed).isTextKey);
        QVERIFY(mapKey(Qt::Key_E, Qt::ShiftModifier, composed.toUpper()).isTextKey);
        QCOMPARE(mapKey(Qt::Key_E, Qt::ControlModifier, composed).keycode, akey::A + 4);   // a chord stays one
        QCOMPARE(mapKey(Qt::Key_A, Qt::NoModifier, QString(QChar(0x0444))).keycode, akey::A);   // Cyrillic ef: no A in it
    }

    void digit_is_text()
    {
        const KeyMapping d = mapKey(Qt::Key_5, Qt::NoModifier, QStringLiteral("5"));
        QVERIFY(d.isTextKey);
        QVERIFY(mapKey(Qt::Key_Comma, Qt::NoModifier, QStringLiteral(",")).isTextKey);
        QVERIFY(mapKey(Qt::Key_Exclam, Qt::ShiftModifier, QStringLiteral("!")).isTextKey);
        // Unmapped, non-printable: nothing to send.
        const KeyMapping f1 = mapKey(Qt::Key_F1, Qt::NoModifier, QString());
        QCOMPARE(f1.keycode, 0);
        QVERIFY(!f1.isTextKey);
    }

    void ctrl_letter_raw_not_text()
    {
        const KeyMapping c = mapKey(Qt::Key_C, Qt::ControlModifier, QStringLiteral("\x03"));
        QCOMPARE(c.keycode, akey::A + 2);
        QVERIFY(!c.isTextKey);
        // With Ctrl, digits/punctuation go raw too (no text event for a chord).
        QCOMPARE(mapKey(Qt::Key_5, Qt::ControlModifier, QString()).keycode, akey::Digit0 + 5);
        QVERIFY(!mapKey(Qt::Key_5, Qt::ControlModifier, QString()).isTextKey);
        QCOMPARE(mapKey(Qt::Key_Minus, Qt::ControlModifier, QString()).keycode, akey::Minus);
        // Windows AltGr arrives as Ctrl+Alt with printable text: that is typing, not a chord.
        QVERIFY(mapKey(Qt::Key_At, Qt::ControlModifier | Qt::AltModifier, QStringLiteral("@")).isTextKey);
    }

    void meta_state_shift_ctrl()
    {
        QCOMPARE(metaState(Qt::ShiftModifier | Qt::ControlModifier),
                 ameta::ShiftOn | ameta::ShiftLeftOn | ameta::CtrlOn | ameta::CtrlLeftOn);
        QCOMPARE(metaState(Qt::AltModifier), ameta::AltOn | ameta::AltLeftOn);
        QCOMPARE(metaState(Qt::MetaModifier), ameta::MetaOn | ameta::MetaLeftOn);
        QCOMPARE(metaState(Qt::NoModifier), 0);
        QCOMPARE(metaState(Qt::KeypadModifier), 0);
    }

    // A raw letter is typed by the device from its keycode and meta state: without the lock bit
    // a host CapsLock would type lowercase (scrcpy sends AMETA_CAPS_LOCK_ON too).
    void meta_state_carries_caps_lock()
    {
        QCOMPARE(metaState(Qt::NoModifier, true), ameta::CapsLockOn);
        QCOMPARE(metaState(Qt::ShiftModifier, true), ameta::ShiftOn | ameta::ShiftLeftOn | ameta::CapsLockOn);
        QCOMPARE(metaState(Qt::ShiftModifier, false), ameta::ShiftOn | ameta::ShiftLeftOn);
    }

    void key_events_carry_the_host_caps_lock()
    {
        showView();
        QSignalSpy spy(m_view.get(), &VideoView::key);
        QTest::keyClick(m_view.get(), Qt::Key_A);
        QCOMPARE(spy.count(), 2);
        const qint32 lock = hostCapsLockOn() ? ameta::CapsLockOn : 0;
        QCOMPARE(spy.at(0).at(2).value<qint32>(), lock);
        QCOMPARE(spy.at(1).at(2).value<qint32>(), lock);
    }

    // ---- YUV -> RGB (QPainter fallback) ------------------------------------------------------

    void yuv_to_rgb_limited_range()
    {
        QCOMPARE(yuv420ToImage(makeFrame(4, 4, 16, 128, 128)).pixel(1, 1), qRgb(0, 0, 0));
        QCOMPARE(yuv420ToImage(makeFrame(4, 4, 235, 128, 128)).pixel(1, 1), qRgb(255, 255, 255));
        const QImage red = yuv420ToImage(makeFrame(3, 3, 63, 102, 240, 5));   // odd size + padded strides
        QCOMPARE(red.size(), QSize(3, 3));
        QVERIFY2(near(red.pixel(2, 2), 255, 0, 0), qPrintable(QString::number(red.pixel(2, 2), 16)));
        QVERIFY(yuv420ToImage(VideoFrame{}).isNull());
        VideoFrame truncated = makeFrame(4, 4);
        truncated.planes[2].chop(1);
        QVERIFY(yuv420ToImage(truncated).isNull());
    }

    void yuv_to_rgb_honours_matrix_and_range()
    {
        const auto frame = [](uchar y, uchar u, uchar v, VideoFrame::ColorMatrix m, bool full) {
            VideoFrame f = makeFrame(4, 4, y, u, v);
            f.matrix = m;
            f.fullRange = full;
            return f;
        };
        using M = VideoFrame::ColorMatrix;
        // Full range: 0 is black, 255 white, and 235 stays a light grey (limited would clip it to white).
        QCOMPARE(yuv420ToImage(frame(0, 128, 128, M::Bt709, true)).pixel(1, 1), qRgb(0, 0, 0));
        QCOMPARE(yuv420ToImage(frame(255, 128, 128, M::Bt709, true)).pixel(1, 1), qRgb(255, 255, 255));
        QVERIFY(near(yuv420ToImage(frame(235, 128, 128, M::Bt709, true)).pixel(1, 1), 235, 235, 235, 1));
        // Pure red in each matrix (limited range): BT.601 is Y'CbCr 81/90/240, BT.709 63/102/240.
        const QRgb red601 = yuv420ToImage(frame(81, 90, 240, M::Bt601, false)).pixel(1, 1);
        QVERIFY2(near(red601, 255, 0, 0), qPrintable(QString::number(red601, 16)));
        const QRgb red709as601 = yuv420ToImage(frame(63, 102, 240, M::Bt601, false)).pixel(1, 1);
        QVERIFY2(!near(red709as601, 255, 0, 0, 8), qPrintable(QString::number(red709as601, 16)));   // the matrix matters
        // Full-range BT.601 red: 76/85/255.
        const QRgb redFull = yuv420ToImage(frame(76, 85, 255, M::Bt601, true)).pixel(1, 1);
        QVERIFY2(near(redFull, 255, 0, 0), qPrintable(QString::number(redFull, 16)));

        // The same table drives the GL shader's uniforms.
        const YuvCoefficients lim709 = yuvCoefficients(makeFrame(2, 2));
        QCOMPARE(lim709.yScale, 1.1644f);
        QCOMPARE(lim709.yOffset, 0.0625f);
        QCOMPARE(lim709.rv, 1.7927f);
        QCOMPARE(lim709.gu, 0.2132f);
        QCOMPARE(lim709.gv, 0.5329f);
        QCOMPARE(lim709.bu, 2.1124f);
        const YuvCoefficients full601 = yuvCoefficients(frame(0, 0, 0, M::Bt601, true));
        QCOMPARE(full601.yScale, 1.0f);
        QCOMPARE(full601.yOffset, 0.0f);
        QCOMPARE(full601.rv, 1.402f);
        QCOMPARE(full601.bu, 1.772f);
    }

    // ---- VideoView (offscreen) ---------------------------------------------------------------

    void present_updates_frame_size_and_rect()
    {
        showView();
        QVERIFY(!m_view->hasFrame());
        QCOMPARE(m_view->presentedFrameSize(), QSize(0, 0));
        m_view->present(makeFrame(100, 200));
        QVERIFY(m_view->hasFrame());
        QCOMPARE(m_view->presentedFrameSize(), QSize(100, 200));
        QCOMPARE(m_view->displayedVideoRect(), QRect(100, 0, 200, 400));
        QCOMPARE(m_view->lastFrame().size(), QSize(100, 200));
        m_view->present(makeFrame(200, 100));   // rotation
        QCOMPARE(m_view->presentedFrameSize(), QSize(200, 100));
        QCOMPARE(m_view->displayedVideoRect(), QRect(0, 100, 400, 200));
    }

    void view_widget_setup()
    {
        showView();
        QCOMPARE(m_view->focusPolicy(), Qt::StrongFocus);
        QCOMPARE(m_view->contextMenuPolicy(), Qt::NoContextMenu);
        QVERIFY(!m_view->hasMouseTracking());
        m_view->setCursorHidden(true);
        QCOMPARE(m_view->cursor().shape(), Qt::BlankCursor);
        m_view->setCursorHidden(false);
        QCOMPARE(m_view->cursor().shape(), Qt::ArrowCursor);
    }

    void fallback_paints_frame_in_video_rect()
    {
        showView();
        m_view->present(makeFrame(100, 200, 63, 102, 240));   // BT.709 limited red
        const QImage img = m_view->grab().toImage();
        QVERIFY(!img.isNull());
        const auto at = [&img](int x, int y) {   // logical -> device pixels
            return img.pixel((QPointF(x, y) * img.devicePixelRatio()).toPoint());
        };
        QVERIFY2(near(at(200, 200), 255, 0, 0), qPrintable(QString::number(at(200, 200), 16)));
        QVERIFY2(near(at(50, 200), 0, 0, 0), qPrintable(QString::number(at(50, 200), 16)));     // left bar
        QVERIFY2(near(at(350, 200), 0, 0, 0), qPrintable(QString::number(at(350, 200), 16)));   // right bar
    }

    void forced_gl_failure_still_paints()
    {
        // Offscreen has no GL, so initializeGL never runs here; this guards that the hook leaves the
        // fallback quiet and painting. The real forced-failure path is checked by hand (task report).
        qputenv("SP_VIDEOVIEW_FORCE_GL_FAIL", "1");
        const auto restore = qScopeGuard([] { qunsetenv("SP_VIDEOVIEW_FORCE_GL_FAIL"); });
        showView();
        m_view->present(makeFrame(100, 200, 63, 102, 240));
        const QImage img = m_view->grab().toImage();
        const QPoint centre = (QPointF(200, 200) * img.devicePixelRatio()).toPoint();
        QVERIFY2(near(img.pixel(centre), 255, 0, 0), qPrintable(QString::number(img.pixel(centre), 16)));
    }

    void shaders_embedded()
    {
        showView();
        for (const char* name : {"yuv.vert", "yuv.frag", "yuv_120.vert", "yuv_120.frag"}) {
            QFile f(QStringLiteral(":/sp/shaders/") + QLatin1String(name));
            QVERIFY2(f.open(QIODevice::ReadOnly), name);
            const QByteArray src = f.readAll();
            QVERIFY2(src.startsWith(QByteArray(name).contains("120") ? "#version 120" : "#version 330 core"), name);
        }
        QFile frag(QStringLiteral(":/sp/shaders/yuv.frag"));
        QVERIFY(frag.open(QIODevice::ReadOnly));
        const QByteArray src = frag.readAll();
        // The coefficients are uniforms now (yuvCoefficients(): BT.601/BT.709, limited/full range).
        for (const char* k : {"uniform vec2 yuvY", "uniform vec4 yuvC"})
            QVERIFY2(src.contains(k), k);
        QFile frag120(QStringLiteral(":/sp/shaders/yuv_120.frag"));
        QVERIFY(frag120.open(QIODevice::ReadOnly));
        const QByteArray src120 = frag120.readAll();
        for (const char* k : {"uniform vec2 yuvY", "uniform vec4 yuvC"})
            QVERIFY2(src120.contains(k), k);
    }

    void left_press_emits_touch_down_in_frame_coords()
    {
        showView();
        m_view->present(makeFrame(100, 200));
        QSignalSpy spy(m_view.get(), &VideoView::touch);
        QTest::mousePress(m_view.get(), Qt::LeftButton, Qt::NoModifier, QPoint(200, 200));
        QCOMPARE(spy.count(), 1);
        const QList<QVariant> a = spy.at(0);
        QCOMPARE(action(a), MotionAction::Down);
        QCOMPARE(pointer(a), kPointerGenericFinger);
        QCOMPARE(pos(a), QPoint(50, 100));
        QCOMPARE(size(a), QSize(100, 200));
        QCOMPARE(a.at(4).toFloat(), 1.0f);
        QCOMPARE(a.at(5).value<qint32>(), kButtonPrimary);
        QCOMPARE(a.at(6).value<qint32>(), kButtonPrimary);

        QTest::mouseRelease(m_view.get(), Qt::LeftButton, Qt::NoModifier, QPoint(200, 200));
        QCOMPARE(spy.count(), 2);
        QCOMPARE(action(spy.at(1)), MotionAction::Up);
        QCOMPARE(pointer(spy.at(1)), kPointerGenericFinger);
        QCOMPARE(spy.at(1).at(4).toFloat(), 0.0f);
        QCOMPARE(spy.at(1).at(6).value<qint32>(), 0);
    }

    void press_in_letterbox_ignored()
    {
        showView();
        m_view->present(makeFrame(100, 200));
        QSignalSpy spy(m_view.get(), &VideoView::touch);
        QTest::mousePress(m_view.get(), Qt::LeftButton, Qt::NoModifier, QPoint(50, 200));
        sendMouse(m_view.get(), QEvent::MouseMove, QPoint(200, 200), Qt::NoButton, Qt::LeftButton);
        QTest::mouseRelease(m_view.get(), Qt::LeftButton, Qt::NoModifier, QPoint(200, 200));
        QCOMPARE(spy.count(), 0);
    }

    void press_without_frame_ignored()
    {
        showView();
        QSignalSpy spy(m_view.get(), &VideoView::touch);
        QTest::mousePress(m_view.get(), Qt::LeftButton, Qt::NoModifier, QPoint(200, 200));
        QTest::mouseRelease(m_view.get(), Qt::LeftButton, Qt::NoModifier, QPoint(200, 200));
        QCOMPARE(spy.count(), 0);
    }

    void drag_outside_clamped()
    {
        showView();
        m_view->present(makeFrame(100, 200));
        QSignalSpy spy(m_view.get(), &VideoView::touch);
        QTest::mousePress(m_view.get(), Qt::LeftButton, Qt::NoModifier, QPoint(200, 200));
        sendMouse(m_view.get(), QEvent::MouseMove, QPoint(-50, 500), Qt::NoButton, Qt::LeftButton);
        QCOMPARE(spy.count(), 2);
        QCOMPARE(action(spy.at(1)), MotionAction::Move);
        QCOMPARE(pointer(spy.at(1)), kPointerGenericFinger);
        QCOMPARE(pos(spy.at(1)), QPoint(0, 199));
        QCOMPARE(size(spy.at(1)), QSize(100, 200));
        QCOMPARE(spy.at(1).at(4).toFloat(), 1.0f);
        QCOMPARE(spy.at(1).at(6).value<qint32>(), kButtonPrimary);
        sendMouse(m_view.get(), QEvent::MouseButtonRelease, QPoint(500, -20), Qt::LeftButton, Qt::NoButton);
        QCOMPARE(spy.count(), 3);
        QCOMPARE(action(spy.at(2)), MotionAction::Up);
        QCOMPARE(pos(spy.at(2)), QPoint(99, 0));
    }

    void right_button_emits_back()
    {
        showView();
        m_view->present(makeFrame(100, 200));
        QSignalSpy back(m_view.get(), &VideoView::backOrScreenOn);
        QSignalSpy touch(m_view.get(), &VideoView::touch);
        QTest::mousePress(m_view.get(), Qt::RightButton, Qt::NoModifier, QPoint(200, 200));
        QTest::mouseRelease(m_view.get(), Qt::RightButton, Qt::NoModifier, QPoint(200, 200));
        QCOMPARE(back.count(), 2);
        QCOMPARE(back.at(0).at(0).value<KeyAction>(), KeyAction::Down);
        QCOMPARE(back.at(1).at(0).value<KeyAction>(), KeyAction::Up);
        QCOMPARE(touch.count(), 0);
    }

    void other_buttons_emit_system_keys()
    {
        showView();
        m_view->present(makeFrame(100, 200));
        QSignalSpy home(m_view.get(), &VideoView::homeKey);
        QSignalSpy apps(m_view.get(), &VideoView::appSwitchKey);
        QSignalSpy panel(m_view.get(), &VideoView::notificationPanel);
        for (Qt::MouseButton b : {Qt::MiddleButton, Qt::BackButton, Qt::ForwardButton}) {
            QTest::mousePress(m_view.get(), b, Qt::NoModifier, QPoint(200, 200));
            QTest::mouseRelease(m_view.get(), b, Qt::NoModifier, QPoint(200, 200));
        }
        QCOMPARE(home.count(), 2);
        QCOMPARE(home.at(0).at(0).value<KeyAction>(), KeyAction::Down);
        QCOMPARE(home.at(1).at(0).value<KeyAction>(), KeyAction::Up);
        QCOMPARE(apps.count(), 2);
        QCOMPARE(apps.at(1).at(0).value<KeyAction>(), KeyAction::Up);
        QCOMPARE(panel.count(), 1);
    }

    void wheel_emits_scroll_one_notch()
    {
        showView();
        m_view->present(makeFrame(100, 200));
        QSignalSpy spy(m_view.get(), &VideoView::scroll);
        QWheelEvent e(QPointF(200, 200), QPointF(m_view->mapToGlobal(QPoint(200, 200))), QPoint(), QPoint(0, 120),
                      Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
        QApplication::sendEvent(m_view.get(), &e);
        QCOMPARE(spy.count(), 1);
        QCOMPARE(spy.at(0).at(0).toPoint(), QPoint(50, 100));
        QCOMPARE(spy.at(0).at(1).toSize(), QSize(100, 200));
        QCOMPARE(spy.at(0).at(2).toFloat(), 0.0f);
        QCOMPARE(spy.at(0).at(3).toFloat(), 1.0f);
    }

    // Qt's horizontal deltas are positive for a wheel moved to the LEFT (QWheelEvent::inverted()
    // docs; Windows flips WM_MOUSEHWHEEL, xcb maps button 6 = left to +120), while Android's
    // AXIS_HSCROLL and scrcpy's hscroll are positive to the right: the sign must flip.
    void horizontal_wheel_is_positive_to_the_right()
    {
        showView();
        m_view->present(makeFrame(100, 200));
        QSignalSpy spy(m_view.get(), &VideoView::scroll);
        const QPointF at(200, 200);
        const QPointF global(m_view->mapToGlobal(QPoint(200, 200)));
        QWheelEvent left(at, global, QPoint(), QPoint(120, 0), Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
        QApplication::sendEvent(m_view.get(), &left);
        QWheelEvent right(at, global, QPoint(), QPoint(-120, 0), Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false);
        QApplication::sendEvent(m_view.get(), &right);
        // A touchpad's pixel deltas follow the same convention.
        QWheelEvent swipe(at, global, QPoint(-60, 0), QPoint(-120, 0), Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase,
                          false);
        QApplication::sendEvent(m_view.get(), &swipe);
        QCOMPARE(spy.count(), 3);
        QCOMPARE(spy.at(0).at(2).toFloat(), -1.0f);
        QCOMPARE(spy.at(0).at(3).toFloat(), 0.0f);
        QCOMPARE(spy.at(1).at(2).toFloat(), 1.0f);
        QCOMPARE(spy.at(2).at(2).toFloat(), 1.0f);
    }

    void ctrl_click_adds_virtual_finger()
    {
        showView();
        m_view->present(makeFrame(100, 200));
        QSignalSpy spy(m_view.get(), &VideoView::touch);
        // Frame (10,20) is widget (100 + 10*2, 20*2); Ctrl mirrors both axes about the centre.
        QTest::mousePress(m_view.get(), Qt::LeftButton, Qt::ControlModifier, QPoint(120, 40));
        QCOMPARE(spy.count(), 2);
        QCOMPARE(action(spy.at(0)), MotionAction::Down);
        QCOMPARE(pointer(spy.at(0)), kPointerGenericFinger);
        QCOMPARE(pos(spy.at(0)), QPoint(10, 20));
        QCOMPARE(action(spy.at(1)), MotionAction::Down);
        QCOMPARE(pointer(spy.at(1)), kPointerVirtualFinger);
        QCOMPARE(pos(spy.at(1)), QPoint(90, 180));
        QCOMPARE(size(spy.at(1)), QSize(100, 200));
        QCOMPARE(spy.at(1).at(4).toFloat(), 1.0f);
        QCOMPARE(spy.at(1).at(5).value<qint32>(), 0);
        QCOMPARE(spy.at(1).at(6).value<qint32>(), 0);

        // The virtual finger follows every move, mirrored, even after Ctrl is released.
        sendMouse(m_view.get(), QEvent::MouseMove, QPoint(140, 60), Qt::NoButton, Qt::LeftButton);
        QCOMPARE(spy.count(), 4);
        QCOMPARE(pointer(spy.at(2)), kPointerGenericFinger);
        QCOMPARE(pos(spy.at(2)), QPoint(20, 30));
        QCOMPARE(pointer(spy.at(3)), kPointerVirtualFinger);
        QCOMPARE(action(spy.at(3)), MotionAction::Move);
        QCOMPARE(pos(spy.at(3)), QPoint(80, 170));

        QTest::mouseRelease(m_view.get(), Qt::LeftButton, Qt::NoModifier, QPoint(140, 60));
        QCOMPARE(spy.count(), 6);
        QCOMPARE(action(spy.at(4)), MotionAction::Up);
        QCOMPARE(pointer(spy.at(4)), kPointerGenericFinger);
        QCOMPARE(action(spy.at(5)), MotionAction::Up);
        QCOMPARE(pointer(spy.at(5)), kPointerVirtualFinger);
        QCOMPARE(spy.at(5).at(4).toFloat(), 0.0f);
    }

    void shift_and_ctrl_shift_mirror_one_axis()
    {
        showView();
        m_view->present(makeFrame(100, 200));
        QSignalSpy spy(m_view.get(), &VideoView::touch);
        QTest::mousePress(m_view.get(), Qt::LeftButton, Qt::ShiftModifier, QPoint(120, 40));
        QCOMPARE(spy.count(), 2);
        QCOMPARE(pos(spy.at(1)), QPoint(90, 20));    // Shift: invert x only
        QTest::mouseRelease(m_view.get(), Qt::LeftButton, Qt::ShiftModifier, QPoint(120, 40));
        spy.clear();
        QTest::mousePress(m_view.get(), Qt::LeftButton, Qt::ControlModifier | Qt::ShiftModifier, QPoint(120, 40));
        QCOMPARE(spy.count(), 2);
        QCOMPARE(pos(spy.at(1)), QPoint(10, 180));   // Ctrl+Shift: invert y only
        QTest::mouseRelease(m_view.get(), Qt::LeftButton, Qt::NoModifier, QPoint(120, 40));
    }

    void input_disabled_emits_nothing()
    {
        showView();
        m_view->present(makeFrame(100, 200));
        m_view->setInputEnabled(false);
        QSignalSpy touch(m_view.get(), &VideoView::touch);
        QSignalSpy key(m_view.get(), &VideoView::key);
        QTest::mousePress(m_view.get(), Qt::LeftButton, Qt::NoModifier, QPoint(200, 200));
        QTest::mouseRelease(m_view.get(), Qt::LeftButton, Qt::NoModifier, QPoint(200, 200));
        sendKey(QEvent::KeyPress, Qt::Key_A, QStringLiteral("a"));
        QCOMPARE(touch.count(), 0);
        QCOMPARE(key.count(), 0);
    }

    void disable_input_mid_press_lifts_finger_and_keys()
    {
        showView();
        m_view->present(makeFrame(100, 200));
        QSignalSpy touch(m_view.get(), &VideoView::touch);
        QSignalSpy key(m_view.get(), &VideoView::key);
        QTest::mousePress(m_view.get(), Qt::LeftButton, Qt::ControlModifier, QPoint(120, 40));
        sendKey(QEvent::KeyPress, Qt::Key_A, QStringLiteral("a"));
        QCOMPARE(touch.count(), 2);
        QCOMPARE(key.count(), 1);

        m_view->setInputEnabled(false);
        QCOMPARE(touch.count(), 4);
        QCOMPARE(action(touch.at(2)), MotionAction::Up);
        QCOMPARE(pointer(touch.at(2)), kPointerGenericFinger);
        QCOMPARE(pos(touch.at(2)), QPoint(10, 20));
        QCOMPARE(action(touch.at(3)), MotionAction::Up);
        QCOMPARE(pointer(touch.at(3)), kPointerVirtualFinger);
        QCOMPARE(pos(touch.at(3)), QPoint(90, 180));
        QCOMPARE(key.count(), 2);
        QCOMPARE(key.at(1).at(0).value<KeyAction>(), KeyAction::Up);
        QCOMPARE(key.at(1).at(1).value<qint32>(), akey::A);

        QTest::mouseRelease(m_view.get(), Qt::LeftButton, Qt::NoModifier, QPoint(120, 40));
        QCOMPARE(touch.count(), 4);   // nothing more once disabled
    }

    void disable_input_releases_held_system_buttons()
    {
        showView();
        m_view->present(makeFrame(100, 200));
        QSignalSpy back(m_view.get(), &VideoView::backOrScreenOn);
        QSignalSpy home(m_view.get(), &VideoView::homeKey);
        QSignalSpy apps(m_view.get(), &VideoView::appSwitchKey);
        QTest::mousePress(m_view.get(), Qt::RightButton, Qt::NoModifier, QPoint(200, 200));
        QTest::mousePress(m_view.get(), Qt::MiddleButton, Qt::NoModifier, QPoint(200, 200));
        QTest::mousePress(m_view.get(), Qt::BackButton, Qt::NoModifier, QPoint(200, 200));
        QCOMPARE(back.count(), 1);
        QCOMPARE(home.count(), 1);
        QCOMPARE(apps.count(), 1);

        m_view->setInputEnabled(false);
        QCOMPARE(back.count(), 2);
        QCOMPARE(back.at(1).at(0).value<KeyAction>(), KeyAction::Up);
        QCOMPARE(home.count(), 2);
        QCOMPARE(home.at(1).at(0).value<KeyAction>(), KeyAction::Up);
        QCOMPARE(apps.count(), 2);
        QCOMPARE(apps.at(1).at(0).value<KeyAction>(), KeyAction::Up);

        // the late physical releases send nothing more, even once input is back on
        m_view->setInputEnabled(true);
        QTest::mouseRelease(m_view.get(), Qt::RightButton, Qt::NoModifier, QPoint(200, 200));
        QTest::mouseRelease(m_view.get(), Qt::MiddleButton, Qt::NoModifier, QPoint(200, 200));
        QTest::mouseRelease(m_view.get(), Qt::BackButton, Qt::NoModifier, QPoint(200, 200));
        QCOMPARE(back.count(), 2);
        QCOMPARE(home.count(), 2);
        QCOMPARE(apps.count(), 2);

        // a second disable with nothing held sends nothing
        m_view->setInputEnabled(false);
        QCOMPARE(back.count() + home.count() + apps.count(), 6);
    }

    void focus_out_mid_drag_lifts_finger()
    {
        showView();
        m_view->present(makeFrame(100, 200));
        QSignalSpy touch(m_view.get(), &VideoView::touch);
        QTest::mousePress(m_view.get(), Qt::LeftButton, Qt::NoModifier, QPoint(200, 200));
        sendMouse(m_view.get(), QEvent::MouseMove, QPoint(220, 240), Qt::NoButton, Qt::LeftButton);
        QFocusEvent out(QEvent::FocusOut, Qt::ActiveWindowFocusReason);
        QApplication::sendEvent(m_view.get(), &out);
        QCOMPARE(touch.count(), 3);
        QCOMPARE(action(touch.at(2)), MotionAction::Up);
        QCOMPARE(pos(touch.at(2)), QPoint(60, 120));   // last finger position
        sendMouse(m_view.get(), QEvent::MouseMove, QPoint(240, 260), Qt::NoButton, Qt::LeftButton);
        QTest::mouseRelease(m_view.get(), Qt::LeftButton, Qt::NoModifier, QPoint(240, 260));
        QCOMPARE(touch.count(), 3);   // the gesture is over
    }

    // Found in the bug sweep: focus loss lifted the finger and the keys but not a held right /
    // middle / X1 button, so Alt+Tab with the right button down left BACK pressed on the device
    // (the physical release goes to the other window).
    void focus_out_releases_held_system_buttons()
    {
        showView();
        m_view->present(makeFrame(100, 200));
        QSignalSpy back(m_view.get(), &VideoView::backOrScreenOn);
        QSignalSpy home(m_view.get(), &VideoView::homeKey);
        QTest::mousePress(m_view.get(), Qt::RightButton, Qt::NoModifier, QPoint(200, 200));
        QTest::mousePress(m_view.get(), Qt::MiddleButton, Qt::NoModifier, QPoint(200, 200));
        QCOMPARE(back.count(), 1);
        QCOMPARE(home.count(), 1);
        QFocusEvent out(QEvent::FocusOut, Qt::ActiveWindowFocusReason);
        QApplication::sendEvent(m_view.get(), &out);
        QCOMPARE(back.count(), 2);
        QCOMPARE(back.at(1).at(0).value<KeyAction>(), KeyAction::Up);
        QCOMPARE(home.count(), 2);
        QCOMPARE(home.at(1).at(0).value<KeyAction>(), KeyAction::Up);
        QTest::mouseRelease(m_view.get(), Qt::RightButton, Qt::NoModifier, QPoint(200, 200));   // late: nothing more
        QTest::mouseRelease(m_view.get(), Qt::MiddleButton, Qt::NoModifier, QPoint(200, 200));
        QCOMPARE(back.count(), 2);
        QCOMPARE(home.count(), 2);
    }

    void key_a_emits_keycode_down_up()
    {
        showView();
        QSignalSpy spy(m_view.get(), &VideoView::key);
        QSignalSpy text(m_view.get(), &VideoView::text);
        QTest::keyClick(m_view.get(), Qt::Key_A);
        QCOMPARE(spy.count(), 2);
        QCOMPARE(spy.at(0).at(0).value<KeyAction>(), KeyAction::Down);
        QCOMPARE(spy.at(0).at(1).value<qint32>(), akey::A);
        QCOMPARE(spy.at(0).at(2).value<qint32>(), hostCapsLockOn() ? ameta::CapsLockOn : 0);
        QCOMPARE(spy.at(0).at(3).value<quint32>(), 0u);
        QCOMPARE(spy.at(1).at(0).value<KeyAction>(), KeyAction::Up);
        QCOMPARE(spy.at(1).at(1).value<qint32>(), akey::A);
        QCOMPARE(text.count(), 0);
    }

    void hid_mode_emits_usages_not_keycodes_or_text()
    {
        showView();
        m_view->setHidKeyboard(true);
        QSignalSpy hid(m_view.get(), &VideoView::hidKey);
        QSignalSpy key(m_view.get(), &VideoView::key);
        QSignalSpy text(m_view.get(), &VideoView::text);
        // QTest presses and releases the modifier key around each click.
        QTest::keyClick(m_view.get(), Qt::Key_A, Qt::ShiftModifier);
        QTest::keyClick(m_view.get(), Qt::Key_1, Qt::ShiftModifier);   // "!" is text in SDK mode
        QCOMPARE(key.count(), 0);
        QCOMPARE(text.count(), 0);
        const QList<QPair<int, bool>> expected{{0xE1, true}, {0x04, true}, {0x04, false}, {0xE1, false},
                                               {0xE1, true}, {0x1E, true}, {0x1E, false}, {0xE1, false}};
        QCOMPARE(hid.count(), expected.size());
        for (int i = 0; i < expected.size(); ++i) {
            QCOMPARE(hid.at(i).at(0).toInt(), expected.at(i).first);
            QCOMPARE(hid.at(i).at(1).toBool(), expected.at(i).second);
        }
    }

    void hid_mode_ignores_autorepeat_and_releases_on_focus_loss()
    {
        showView();
        m_view->setHidKeyboard(true);
        QSignalSpy hid(m_view.get(), &VideoView::hidKey);
        QKeyEvent press(QEvent::KeyPress, Qt::Key_A, Qt::NoModifier, QStringLiteral("a"));
        QKeyEvent repeat(QEvent::KeyPress, Qt::Key_A, Qt::NoModifier, QStringLiteral("a"), true);
        QCoreApplication::sendEvent(m_view.get(), &press);
        QCoreApplication::sendEvent(m_view.get(), &repeat);
        QCoreApplication::sendEvent(m_view.get(), &repeat);
        QCOMPARE(hid.count(), 1);
        m_view->setInputEnabled(false);   // as on focus loss: nothing stays pressed on the device
        QCOMPARE(hid.count(), 2);
        QCOMPARE(hid.at(1).at(0).toInt(), 0x04);
        QCOMPARE(hid.at(1).at(1).toBool(), false);
        m_view->setInputEnabled(true);

        // Leaving HID mode releases what was pressed in it.
        QCoreApplication::sendEvent(m_view.get(), &press);
        m_view->setHidKeyboard(false);
        QCOMPARE(hid.count(), 4);
        QCOMPARE(hid.at(3).at(1).toBool(), false);
    }

    // Ctrl went down while another widget had the focus (Ctrl+Tab to this tab), then C.
    void hid_mode_presses_a_modifier_held_before_the_focus()
    {
        showView();
        m_view->setHidKeyboard(true);
        QSignalSpy hid(m_view.get(), &VideoView::hidKey);
        sendKey(QEvent::KeyPress, Qt::Key_C, Qt::ControlModifier);
        sendKey(QEvent::KeyRelease, Qt::Key_C, Qt::ControlModifier);
        sendKey(QEvent::KeyRelease, Qt::Key_Control, Qt::NoModifier);
        QCOMPARE(hidEvents(hid), (HidEvents{{0xE0, true}, {0x06, true}, {0x06, false}, {0xE0, false}}));

        // Its release went to another window: the next key must not be a chord.
        hid.clear();
        sendKey(QEvent::KeyPress, Qt::Key_C, Qt::ShiftModifier);
        sendKey(QEvent::KeyRelease, Qt::Key_C, Qt::ShiftModifier);
        sendKey(QEvent::KeyPress, Qt::Key_D, Qt::NoModifier);
        QCOMPARE(hidEvents(hid), (HidEvents{{0xE1, true}, {0x06, true}, {0x06, false}, {0xE1, false}, {0x07, true}}));
    }

#ifdef Q_OS_WIN
    void hid_mode_altgr_is_not_ctrl_altgr()
    {
        showView();
        m_view->setHidKeyboard(true);
        QSignalSpy hid(m_view.get(), &VideoView::hidKey);
        const Qt::KeyboardModifiers altGr = Qt::ControlModifier | Qt::AltModifier;
        sendKey(QEvent::KeyPress, Qt::Key_Control, Qt::ControlModifier, 0x1D, 1000);
        sendKey(QEvent::KeyPress, Qt::Key_Alt, altGr, 0x138, 1000);
        sendKey(QEvent::KeyPress, Qt::Key_Q, altGr, 0x10, 1100);
        sendKey(QEvent::KeyRelease, Qt::Key_Q, altGr, 0x10, 1150);
        sendKey(QEvent::KeyRelease, Qt::Key_Control, Qt::AltModifier, 0x1D, 1200);
        sendKey(QEvent::KeyRelease, Qt::Key_Alt, Qt::NoModifier, 0x138, 1200);
        QCOMPARE(hidEvents(hid), (HidEvents{{0xE0, true}, {0xE0, false}, {0xE6, true}, {0x14, true}, {0x14, false}, {0xE6, false}}));

        // Ctrl and right Alt pressed one after the other by hand stay a chord.
        hid.clear();
        sendKey(QEvent::KeyPress, Qt::Key_Control, Qt::ControlModifier, 0x1D, 2000);
        sendKey(QEvent::KeyPress, Qt::Key_Alt, altGr, 0x138, 2080);
        QCOMPARE(hidEvents(hid), (HidEvents{{0xE0, true}, {0xE6, true}}));
    }

    // Windows reports no release for the first of two Shift keys.
    void hid_mode_last_shift_release_releases_both()
    {
        showView();
        m_view->setHidKeyboard(true);
        QSignalSpy hid(m_view.get(), &VideoView::hidKey);
        sendKey(QEvent::KeyPress, Qt::Key_Shift, Qt::ShiftModifier, 0x2A);
        sendKey(QEvent::KeyPress, Qt::Key_Shift, Qt::ShiftModifier, 0x36);
        sendKey(QEvent::KeyRelease, Qt::Key_Shift, Qt::NoModifier, 0x36);
        QCOMPARE(hidEvents(hid), (HidEvents{{0xE1, true}, {0xE5, true}, {0xE1, false}, {0xE5, false}}));
    }
#endif

    void hid_mode_ctrl_v_still_requests_a_paste()
    {
        showView();
        m_view->setHidKeyboard(true);
        QSignalSpy hid(m_view.get(), &VideoView::hidKey);
        QSignalSpy paste(m_view.get(), &VideoView::pasteRequested);
        QTest::keyClick(m_view.get(), Qt::Key_V, Qt::ControlModifier);
        QCOMPARE(paste.count(), 1);
        QCOMPARE(hid.count(), 2);   // Ctrl down and up; the V itself is the paste
        QCOMPARE(hid.at(0).at(0).toInt(), 0xE0);
        QCOMPARE(hid.at(1).at(0).toInt(), 0xE0);
    }

    void hid_usage_from_scan_codes()
    {
        using namespace sp::ui;
        // Windows: scan code set 1, bit 0x100 = extended.
        QCOMPARE(int(hidUsageFromSet1(0x1E)), 0x04);    // A
        QCOMPARE(int(hidUsageFromSet1(0x10)), 0x14);    // Q position (A on AZERTY: the key, not the letter)
        QCOMPARE(int(hidUsageFromSet1(0x02)), 0x1E);    // 1
        QCOMPARE(int(hidUsageFromSet1(0x0B)), 0x27);    // 0
        QCOMPARE(int(hidUsageFromSet1(0x1C)), 0x28);    // Enter
        QCOMPARE(int(hidUsageFromSet1(0x11C)), 0x58);   // keypad Enter
        QCOMPARE(int(hidUsageFromSet1(0x1D)), 0xE0);    // left Ctrl
        QCOMPARE(int(hidUsageFromSet1(0x11D)), 0xE4);   // right Ctrl
        QCOMPARE(int(hidUsageFromSet1(0x36)), 0xE5);    // right Shift
        QCOMPARE(int(hidUsageFromSet1(0x138)), 0xE6);   // right Alt
        QCOMPARE(int(hidUsageFromSet1(0x148)), 0x52);   // Up
        QCOMPARE(int(hidUsageFromSet1(0x48)), 0x60);    // keypad 8
        QCOMPARE(int(hidUsageFromSet1(0x153)), 0x4C);   // Delete
        QCOMPARE(int(hidUsageFromSet1(0x145)), 0x53);   // NumLock
        QCOMPARE(int(hidUsageFromSet1(0x45)), 0x48);    // Pause
        QCOMPARE(int(hidUsageFromSet1(0x58)), 0x45);    // F12
        QCOMPARE(int(hidUsageFromSet1(0x56)), 0x64);    // the key left of Z on ISO keyboards
        QCOMPARE(int(hidUsageFromSet1(0x15B)), 0xE3);   // left Windows
        QCOMPARE(int(hidUsageFromSet1(0x59)), 0);
        QCOMPARE(int(hidUsageFromSet1(0x1FF)), 0);
        // Linux: evdev key codes.
        QCOMPARE(int(hidUsageFromEvdev(30)), 0x04);     // KEY_A
        QCOMPARE(int(hidUsageFromEvdev(28)), 0x28);     // KEY_ENTER
        QCOMPARE(int(hidUsageFromEvdev(96)), 0x58);     // KEY_KPENTER
        QCOMPARE(int(hidUsageFromEvdev(69)), 0x53);     // KEY_NUMLOCK
        QCOMPARE(int(hidUsageFromEvdev(119)), 0x48);    // KEY_PAUSE
        QCOMPARE(int(hidUsageFromEvdev(103)), 0x52);    // KEY_UP
        QCOMPARE(int(hidUsageFromEvdev(100)), 0xE6);    // KEY_RIGHTALT
        QCOMPARE(int(hidUsageFromEvdev(125)), 0xE3);    // KEY_LEFTMETA
        QCOMPARE(int(hidUsageFromEvdev(88)), 0x45);     // KEY_F12
        QCOMPARE(int(hidUsageFromEvdev(240)), 0);
        // No scan code: the Qt key, as on a US layout.
        QCOMPARE(int(hidUsageFromQtKey(Qt::Key_Z)), 0x1D);
        QCOMPARE(int(hidUsageFromQtKey(Qt::Key_F5)), 0x3E);
        QCOMPARE(int(hidUsageFromQtKey(Qt::Key_Backtab)), 0x2B);
        QCOMPARE(int(hidUsageFromQtKey(Qt::Key_Control)), 0xE0);
        QCOMPARE(int(hidUsageFromQtKey(Qt::Key_VolumeUp)), 0);
    }

    void key_autorepeat_counts_up()
    {
        showView();
        QSignalSpy spy(m_view.get(), &VideoView::key);
        sendKey(QEvent::KeyPress, Qt::Key_A, QStringLiteral("a"));
        sendKey(QEvent::KeyPress, Qt::Key_A, QStringLiteral("a"), Qt::NoModifier, true);
        sendKey(QEvent::KeyPress, Qt::Key_A, QStringLiteral("a"), Qt::NoModifier, true);
        sendKey(QEvent::KeyRelease, Qt::Key_A, QStringLiteral("a"));
        QCOMPARE(spy.count(), 4);
        QCOMPARE(spy.at(1).at(3).value<quint32>(), 1u);
        QCOMPARE(spy.at(2).at(3).value<quint32>(), 2u);
        QCOMPARE(spy.at(3).at(0).value<KeyAction>(), KeyAction::Up);
    }

    void key_digit_emits_text()
    {
        showView();
        QSignalSpy key(m_view.get(), &VideoView::key);
        QSignalSpy text(m_view.get(), &VideoView::text);
        QTest::keyClick(m_view.get(), Qt::Key_5);
        QCOMPARE(text.count(), 1);
        QCOMPARE(text.at(0).at(0).toString(), QStringLiteral("5"));
        QCOMPARE(key.count(), 0);   // no stray Up for a text key either
    }

    void ctrl_v_requests_paste()
    {
        showView();
        QSignalSpy paste(m_view.get(), &VideoView::pasteRequested);
        QSignalSpy key(m_view.get(), &VideoView::key);
        QTest::keyClick(m_view.get(), Qt::Key_V, Qt::ControlModifier);
        QCOMPARE(paste.count(), 1);
        // QTest also clicks Ctrl itself (forwarded as CtrlLeft); V is not forwarded by the view,
        // SessionTab sends it after SET_CLIPBOARD.
        for (const QList<QVariant>& k : key)
            QCOMPARE(k.at(1).value<qint32>(), akey::CtrlLeft);
    }

    void ctrl_shift_v_is_a_normal_key()
    {
        showView();
        QSignalSpy paste(m_view.get(), &VideoView::pasteRequested);
        QSignalSpy key(m_view.get(), &VideoView::key);
        QTest::keyClick(m_view.get(), Qt::Key_V, Qt::ControlModifier | Qt::ShiftModifier);
        QCOMPARE(paste.count(), 0);
        int vDown = 0;
        for (const QList<QVariant>& k : key)
            if (k.at(1).value<qint32>() == akey::A + 21 && k.at(0).value<KeyAction>() == KeyAction::Down) {
                ++vDown;
                QCOMPARE(k.at(2).value<qint32>() & ~ameta::CapsLockOn,
                         ameta::ShiftOn | ameta::ShiftLeftOn | ameta::CtrlOn | ameta::CtrlLeftOn);
            }
        QCOMPARE(vDown, 1);
    }

    void focus_out_releases_held_keys()
    {
        showView();
        QSignalSpy key(m_view.get(), &VideoView::key);
        sendKey(QEvent::KeyPress, Qt::Key_Shift, QString(), Qt::ShiftModifier);
        QFocusEvent out(QEvent::FocusOut, Qt::ActiveWindowFocusReason);
        QApplication::sendEvent(m_view.get(), &out);
        QCOMPARE(key.count(), 2);
        QCOMPARE(key.at(1).at(0).value<KeyAction>(), KeyAction::Up);
        QCOMPARE(key.at(1).at(1).value<qint32>(), akey::ShiftLeft);
        sendKey(QEvent::KeyRelease, Qt::Key_Shift, QString());
        QCOMPARE(key.count(), 2);   // already released
    }

    void focus_in_emits_focus_gained()
    {
        showView();
        QSignalSpy spy(m_view.get(), &VideoView::focusGained);
        QFocusEvent in(QEvent::FocusIn, Qt::MouseFocusReason);
        QApplication::sendEvent(m_view.get(), &in);
        QCOMPARE(spy.count(), 1);
    }

    void tab_not_swallowed_by_focus()
    {
        showView();
        QSignalSpy spy(m_view.get(), &VideoView::key);
        QTest::keyClick(m_view.get(), Qt::Key_Tab);
        QCOMPARE(spy.count(), 2);
        QCOMPARE(spy.at(0).at(1).value<qint32>(), akey::Tab);
    }

    void capture_accepts_shortcut_override_except_escape_chord()
    {
        showView();
        QKeyEvent ctrlW(QEvent::ShortcutOverride, Qt::Key_W, Qt::ControlModifier, QStringLiteral("\x17"));
        ctrlW.ignore();
        QApplication::sendEvent(m_view.get(), &ctrlW);
        QVERIFY(!ctrlW.isAccepted());   // capture off: application shortcuts win

        m_view->setCaptureKeyboard(true);
        ctrlW.ignore();
        QApplication::sendEvent(m_view.get(), &ctrlW);
        QVERIFY(ctrlW.isAccepted());    // capture on: the key goes to the device

        QKeyEvent chord(QEvent::ShortcutOverride, Qt::Key_Escape, Qt::ControlModifier | Qt::AltModifier);
        chord.ignore();
        QApplication::sendEvent(m_view.get(), &chord);
        QVERIFY(!chord.isAccepted());   // the reserved release chord is never captured
    }

private:
    void showView()
    {
        m_view = std::make_unique<VideoView>();
        m_view->resize(400, 400);
        m_view->show();
        QVERIFY(QTest::qWaitForWindowExposed(m_view.get()));
    }

    void sendKey(QEvent::Type type, int key, const QString& text, Qt::KeyboardModifiers mods = Qt::NoModifier,
                 bool autoRepeat = false)
    {
        QKeyEvent e(type, key, mods, text, autoRepeat);
        QApplication::sendEvent(m_view.get(), &e);
    }
};

QTEST_MAIN(VideoViewTest)
#include "video_view_test.moc"
