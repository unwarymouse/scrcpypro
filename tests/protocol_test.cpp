#include "sp/protocol/Constants.h"
#include "sp/protocol/ControlMessage.h"
#include "sp/protocol/DeviceMessage.h"
#include "sp/protocol/FrameHeader.h"

#include <QtTest>

using namespace sp::proto;

namespace {

QByteArray hex(const char* s)
{
    return QByteArray::fromHex(QByteArray(s).replace(' ', ""));
}

const uchar* bytes(const QByteArray& b)
{
    return reinterpret_cast<const uchar*>(b.constData());
}

} // namespace

class ProtocolTest : public QObject
{
    Q_OBJECT

private slots:
    // ---- control messages (client -> server) ----------------------------------------------

    void keycode_down_enter()
    {
        const QByteArray m = injectKeycode(KeyAction::Down, 66, 0, 0);
        QCOMPARE(m.size(), 14);
        QCOMPARE(m, hex("00 00 00000042 00000000 00000000"));
    }

    void keycode_with_meta()
    {
        QCOMPARE(injectKeycode(KeyAction::Up, akey::A, 3, ameta::ShiftOn | ameta::ShiftLeftOn),
                 hex("00 01 0000001d 00000003 00000041"));
    }

    void text_simple()
    {
        QCOMPARE(injectText(QStringLiteral("hi")), hex("01 00000002 6869"));
    }

    void text_truncates_utf8()
    {
        const QString text(301, QChar(0x00E9)); // é = c3 a9 in UTF-8
        const QByteArray m = injectText(text);
        QCOMPARE(m.mid(1, 4), hex("0000012c")); // len field 300
        const QByteArray payload = m.mid(5);
        QCOMPARE(payload.size(), 300);
        QVERIFY(payload.size() % 2 == 0);
        QCOMPARE(QString::fromUtf8(payload), QString(150, QChar(0x00E9)));
    }

    void text_truncates_mid_char()
    {
        // "a" + 300 x é: byte 300 is a continuation byte, so the cut steps back to 299.
        const QString text = QStringLiteral("a") + QString(300, QChar(0x00E9));
        const QByteArray m = injectText(text);
        QCOMPARE(m.mid(1, 4), hex("0000012b")); // 299
        QCOMPARE(m.size(), 5 + 299);
        QCOMPARE(QString::fromUtf8(m.mid(5)), QStringLiteral("a") + QString(149, QChar(0x00E9)));
    }

    void touch_down()
    {
        const QByteArray m = injectTouch(MotionAction::Down, kPointerGenericFinger, {100, 200}, {1080, 2400},
                                         1.0f, kButtonPrimary, kButtonPrimary);
        QCOMPARE(m.size(), 32);
        QCOMPARE(m, hex("02 00 fffffffffffffffe 00000064 000000c8 0438 0960 ffff 00000001 00000001"));
    }

    void touch_up_pressure_zero()
    {
        const QByteArray m = injectTouch(MotionAction::Up, kPointerMouse, {1, 2}, {480, 864}, 0.0f,
                                         kButtonPrimary, 0);
        QCOMPARE(m, hex("02 01 ffffffffffffffff 00000001 00000002 01e0 0360 0000 00000001 00000000"));
    }

    void touch_pressure_half()
    {
        const QByteArray m = injectTouch(MotionAction::Move, kPointerVirtualFinger, {0, 0}, {480, 864}, 0.5f, 0, 0);
        QCOMPARE(m.mid(2, 8), hex("fffffffffffffffd"));
        QCOMPARE(m.mid(22, 2), hex("8000"));
    }

    void scroll_up_one_notch()
    {
        const QByteArray m = injectScroll({10, 20}, {480, 864}, 0.f, 1.f / 16.f, 0);
        QCOMPARE(m.size(), 21);
        QCOMPARE(m, hex("03 0000000a 00000014 01e0 0360 0000 0800 00000000"));
    }

    void scroll_clamps()
    {
        QCOMPARE(injectScroll({0, 0}, {1, 1}, 0.f, 5.f, 0).mid(15, 2), hex("7fff"));
        QCOMPARE(injectScroll({0, 0}, {1, 1}, 0.f, -5.f, 0).mid(15, 2), hex("8000"));
        QCOMPARE(injectScroll({0, 0}, {1, 1}, -5.f, 0.f, 0).mid(13, 2), hex("8000"));
    }

    void back_or_screen_on()
    {
        QCOMPARE(backOrScreenOn(KeyAction::Down), hex("04 00"));
        QCOMPARE(backOrScreenOn(KeyAction::Up), hex("04 01"));
    }

    void panels()
    {
        QCOMPARE(expandNotificationPanel(), hex("05"));
        QCOMPARE(expandSettingsPanel(), hex("06"));
        QCOMPARE(collapsePanels(), hex("07"));
    }

    void get_clipboard_copy()
    {
        QCOMPARE(getClipboard(CopyKey::Copy), hex("08 01"));
    }

    void set_clipboard()
    {
        QCOMPARE(setClipboard(1, true, QStringLiteral("ab")), hex("09 0000000000000001 01 00000002 6162"));
    }

    void set_clipboard_truncates()
    {
        const QByteArray m = setClipboard(0, false, QString(int(kClipboardTextMaxLen) + 10, QLatin1Char('x')));
        QCOMPARE(m.size(), 14 + int(kClipboardTextMaxLen));
        QCOMPARE(m.size(), int(kControlMsgMaxSize));
        QCOMPARE(m.mid(10, 4), hex("0003fff2"));
    }

    void set_display_power_off()
    {
        QCOMPARE(setDisplayPower(false), hex("0a 00"));
        QCOMPARE(setDisplayPower(true), hex("0a 01"));
    }

    void rotate()
    {
        QCOMPARE(rotateDevice(), hex("0b"));
    }

    void open_hard_kb()
    {
        QCOMPARE(openHardKeyboardSettings(), hex("0f"));
    }

    void start_app()
    {
        QCOMPARE(startApp(QStringLiteral("+org.x")), hex("10 06 2b6f72672e78"));
    }

    void reset_video()
    {
        QCOMPARE(resetVideo(), hex("11"));
    }

    void uhid_create()
    {
        QCOMPARE(uhidCreate(1, 0, 0, {}, hex("0501")), hex("0c 0001 0000 0000 00 0002 0501"));
    }

    void uhid_input()
    {
        QCOMPARE(uhidInput(1, QByteArray("\x01\x02", 2)), hex("0d 0001 0002 0102"));
    }

    void uhid_destroy()
    {
        QCOMPARE(uhidDestroy(1), hex("0e 0001"));
    }

    void fixed_point()
    {
        QCOMPARE(toFixedU16(1.0f), quint16(0xFFFF));
        QCOMPARE(toFixedU16(0.5f), quint16(0x8000));
        QCOMPARE(toFixedU16(0.0f), quint16(0));
        QCOMPARE(toFixedI16(1.0f), qint16(0x7FFF));
        QCOMPARE(toFixedI16(-1.0f), qint16(-32768));
        QCOMPARE(toFixedI16(0.25f), qint16(8192));
    }

    // ---- device messages (server -> client) ------------------------------------------------

    void device_msg_clipboard_split()
    {
        DeviceMessageParser p;
        p.append(hex("00 00000003 68"));
        QVERIFY(!p.next().has_value());
        p.append(hex("6970"));
        const auto msg = p.next();
        QVERIFY(msg.has_value());
        QCOMPARE(msg->type, DeviceMsgType::Clipboard);
        QCOMPARE(msg->text, QStringLiteral("hip"));
        QVERIFY(!p.next().has_value());
        QVERIFY(!p.failed());
    }

    void device_msg_ack()
    {
        DeviceMessageParser p;
        p.append(hex("01 0000000000000007"));
        const auto msg = p.next();
        QVERIFY(msg.has_value());
        QCOMPARE(msg->type, DeviceMsgType::AckClipboard);
        QCOMPARE(msg->sequence, quint64(7));
    }

    void device_msg_uhid_output()
    {
        DeviceMessageParser p;
        p.append(hex("02 0001 0002 0a0b"));
        const auto msg = p.next();
        QVERIFY(msg.has_value());
        QCOMPARE(msg->type, DeviceMsgType::UhidOutput);
        QCOMPARE(msg->id, quint16(1));
        QCOMPARE(msg->data, hex("0a0b"));
    }

    void device_msg_two_in_one_buffer()
    {
        DeviceMessageParser p;
        p.append(hex("01 0000000000000002 00 00000002 6f6b"));
        const auto first = p.next();
        QVERIFY(first.has_value());
        QCOMPARE(first->type, DeviceMsgType::AckClipboard);
        QCOMPARE(first->sequence, quint64(2));
        const auto second = p.next();
        QVERIFY(second.has_value());
        QCOMPARE(second->type, DeviceMsgType::Clipboard);
        QCOMPARE(second->text, QStringLiteral("ok"));
        QVERIFY(!p.next().has_value());
    }

    void device_msg_unknown_type_fails()
    {
        DeviceMessageParser p;
        p.append(hex("09 00"));
        QVERIFY(!p.next().has_value());
        QVERIFY(p.failed());
    }

    void device_msg_declared_len_over_max_fails()
    {
        // A 2 GiB clipboard can never fit the 256 KiB buffer: fail at the header, do not stall.
        DeviceMessageParser p;
        p.append(hex("00 7fffffff"));
        QVERIFY(!p.next().has_value());
        QVERIFY(p.failed());

        DeviceMessageParser justOver;
        QByteArray header = hex("00");
        header.append(hex("0003fffc")); // kMaxBuffered - 4: one byte more than fits
        justOver.append(header);
        QVERIFY(!justOver.next().has_value());
        QVERIFY(justOver.failed());
    }

    void device_msg_largest_clipboard_fits()
    {
        DeviceMessageParser p;
        const qsizetype len = DeviceMessageParser::kMaxBuffered - 5;
        QByteArray msg = hex("00");
        msg.append(hex("0003fffb")); // kMaxBuffered - 5
        QVERIFY(!p.next().has_value());
        p.append(msg);
        QVERIFY(!p.next().has_value());
        QVERIFY(!p.failed());
        p.append(QByteArray(len, 'x'));
        const auto out = p.next();
        QVERIFY(out.has_value());
        QCOMPARE(out->text.size(), len);
        QVERIFY(!p.failed());
    }

    void device_msg_overflow_fails()
    {
        DeviceMessageParser p;
        p.append(hex("00 00000010"));
        QVERIFY(!p.next().has_value());
        QVERIFY(!p.failed());
        p.append(QByteArray(1 << 18, 'x')); // more unconsumed bytes than the cap
        QVERIFY(p.failed());
        QVERIFY(!p.next().has_value());
    }

    // ---- video framing -----------------------------------------------------------------------

    void frame_header_config()
    {
        const QByteArray in = hex("8000000000000000 00000010");
        const FrameHeader h = FrameHeader::parse(bytes(in));
        QVERIFY(h.config);
        QVERIFY(!h.keyFrame);
        QCOMPARE(h.ptsUs, qint64(0));
        QCOMPARE(h.size, quint32(16));
    }

    void frame_header_key()
    {
        const QByteArray in = hex("4000000000012345 00000100");
        const FrameHeader h = FrameHeader::parse(bytes(in));
        QVERIFY(!h.config);
        QVERIFY(h.keyFrame);
        QCOMPARE(h.ptsUs, qint64(0x12345));
        QCOMPARE(h.size, quint32(256));
    }

    void frame_header_roundtrip()
    {
        for (const char* s : {"8000000000000000 00000010", "4000000000012345 00000100", "0000000123456789 0000ffff"}) {
            const QByteArray in = hex(s);
            QCOMPARE(FrameHeader::parse(bytes(in)).serialize(), in);
        }
    }

    void codec_meta()
    {
        const QByteArray in = hex("68323634 00000438 00000960");
        const CodecMeta m = CodecMeta::parse(bytes(in));
        QCOMPARE(m.codecId, kCodecH264);
        QCOMPARE(m.width, quint32(1080));
        QCOMPARE(m.height, quint32(2400));
        QCOMPARE(codecName(m.codecId), QStringLiteral("h264"));
        QCOMPARE(codecName(kCodecH265), QStringLiteral("h265"));
        QCOMPARE(codecName(kCodecAV1), QStringLiteral("av1"));
        QCOMPARE(codecName(kCodecDisabled), QStringLiteral("disabled"));
        QCOMPARE(codecName(kCodecError), QStringLiteral("error"));
        QCOMPARE(codecName(0x12345678), QStringLiteral("unknown(0x12345678)"));
    }

    void packet_merger()
    {
        PacketMerger merger;
        QVERIFY(!merger.hasPendingConfig());

        const QByteArray sps = hex("00000167 4d0028");
        Packet config{FrameHeader{true, false, 0, quint32(sps.size())}, sps};
        QVERIFY(!merger.merge(config));
        QVERIFY(merger.hasPendingConfig());

        const QByteArray idr = hex("00000165 8884");
        Packet key{FrameHeader{false, true, 1000, quint32(idr.size())}, idr};
        QVERIFY(merger.merge(key));
        QCOMPARE(key.data, sps + idr);
        QCOMPARE(key.header.size, quint32(key.data.size()));
        QVERIFY(key.header.keyFrame);
        QCOMPARE(key.header.ptsUs, qint64(1000));
        QVERIFY(!merger.hasPendingConfig());

        const QByteArray p = hex("00000141 9a");
        Packet plain{FrameHeader{false, false, 2000, quint32(p.size())}, p};
        QVERIFY(merger.merge(plain));
        QCOMPARE(plain.data, p);

        // Two configs in a row: only the latest is prepended.
        const QByteArray oldSps = hex("00000167 01");
        const QByteArray newSps = hex("00000167 02");
        Packet c1{FrameHeader{true, false, 0, quint32(oldSps.size())}, oldSps};
        Packet c2{FrameHeader{true, false, 0, quint32(newSps.size())}, newSps};
        QVERIFY(!merger.merge(c1));
        QVERIFY(!merger.merge(c2));
        Packet key2{FrameHeader{false, true, 3000, quint32(idr.size())}, idr};
        QVERIFY(merger.merge(key2));
        QCOMPARE(key2.data, newSps + idr);

        // The pending flag is explicit, not "config bytes non-empty".
        Packet empty{FrameHeader{true, false, 0, 0}, QByteArray()};
        QVERIFY(!merger.merge(empty));
        QVERIFY(merger.hasPendingConfig());
        Packet key3{FrameHeader{false, true, 4000, quint32(idr.size())}, idr};
        QVERIFY(merger.merge(key3));
        QCOMPARE(key3.data, idr);
        QVERIFY(!merger.hasPendingConfig());
    }

    void socket_name()
    {
        QCOMPARE(socketName(0x1a2b3c4d), QStringLiteral("scrcpy_1a2b3c4d"));
        QCOMPARE(socketName(7), QStringLiteral("scrcpy_00000007"));
    }
};

QTEST_GUILESS_MAIN(ProtocolTest)
#include "protocol_test.moc"
