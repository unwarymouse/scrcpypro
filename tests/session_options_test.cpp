#include "sp/SessionOptions.h"

#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QtTest>

using sp::SessionOptions;

namespace sp {
// QCOMPARE(SessionOptions, SessionOptions) prints both sides as compact JSON on a mismatch (found by ADL).
char* toString(const SessionOptions& o)
{
    return QTest::toString(QJsonDocument(o.toJson()).toJson(QJsonDocument::Compact));
}
} // namespace sp

class SessionOptionsTest : public QObject
{
    Q_OBJECT

private slots:
    void defaults_server_args()
    {
        const SessionOptions o;
        const QStringList expected{"scid=1a2b3c4d", "log_level=info",   "audio=false",    "max_size=1080",
                                   "tunnel_forward=true", "show_touches=true", "stay_awake=true"};
        QCOMPARE(o.toServerArgs(0x1a2b3c4d, true), expected);
    }

    void scid_zero_padded()
    {
        const SessionOptions o;
        QCOMPARE(o.toServerArgs(0x2a, false).value(0), QStringLiteral("scid=0000002a"));
        QVERIFY(!o.toServerArgs(0x2a, false).contains(QStringLiteral("tunnel_forward=true")));
    }

    void bitrate_not_default()
    {
        SessionOptions o;
        o.bitrateMbps = 4;
        const QStringList args = o.toServerArgs(1, false);
        QVERIFY(args.contains(QStringLiteral("video_bit_rate=4000000")));
        QVERIFY(!args.contains(QStringLiteral("video_bit_rate=8000000")));
        QVERIFY(!SessionOptions().toServerArgs(1, false).join(' ').contains(QStringLiteral("video_bit_rate")));
    }

    void h265_codec()
    {
        SessionOptions o;
        o.codec = SessionOptions::Codec::H265;
        QVERIFY(o.toServerArgs(1, false).contains(QStringLiteral("video_codec=h265")));
        o.codec = SessionOptions::Codec::AV1;
        QVERIFY(o.toServerArgs(1, false).contains(QStringLiteral("video_codec=av1")));
        QVERIFY(!SessionOptions().toServerArgs(1, false).join(' ').contains(QStringLiteral("video_codec")));
    }

    void max_size_zero_omitted()
    {
        SessionOptions o;
        o.maxSize = 0;
        QVERIFY(!o.toServerArgs(1, false).join(' ').contains(QStringLiteral("max_size")));
    }

    void max_fps()
    {
        SessionOptions o;
        o.maxFps = 60;
        QVERIFY(o.toServerArgs(1, false).contains(QStringLiteral("max_fps=60")));
        QVERIFY(!SessionOptions().toServerArgs(1, false).join(' ').contains(QStringLiteral("max_fps")));
    }

    void view_only()
    {
        SessionOptions o;
        o.viewOnly = true;
        QVERIFY(o.toServerArgs(1, false).contains(QStringLiteral("control=false")));
        QVERIFY(!SessionOptions().toServerArgs(1, false).join(' ').contains(QStringLiteral("control=")));
    }

    void turn_screen_off_not_a_server_option()
    {
        // Client-side only: the server args are identical either way; the CLI gets the flag.
        SessionOptions on;
        on.turnScreenOff = true;
        SessionOptions off;
        off.turnScreenOff = false;
        QCOMPARE(on.toServerArgs(1, true), off.toServerArgs(1, true));
        QCOMPARE(on.toServerArgs(1, false), off.toServerArgs(1, false));
        QStringList cliOn = on.toScrcpyCliArgs(QStringLiteral("ABC123"), false);
        const QStringList cliOff = off.toScrcpyCliArgs(QStringLiteral("ABC123"), false);
        QCOMPARE(cliOn.removeAll(QStringLiteral("--turn-screen-off")), qsizetype(1));
        QCOMPARE(cliOn, cliOff);
    }

    void clipboard_autosync_off()
    {
        SessionOptions o;
        o.clipboardAutosync = false;
        QVERIFY(o.toServerArgs(1, false).contains(QStringLiteral("clipboard_autosync=false")));
        QVERIFY(!SessionOptions().toServerArgs(1, false).join(' ').contains(QStringLiteral("clipboard_autosync")));
    }

    void orientation_90()
    {
        SessionOptions o;
        o.orientation = 90;
        QVERIFY(o.toServerArgs(1, false).contains(QStringLiteral("capture_orientation=90")));
        o.orientation = -1;
        QVERIFY(!o.toServerArgs(1, false).join(' ').contains(QStringLiteral("capture_orientation")));
    }

    void crop_passthrough()
    {
        SessionOptions o;
        o.crop = QStringLiteral("1080:1920:0:0");
        const QStringList args = o.toServerArgs(1, false);
        QCOMPARE(args.value(args.size() - 1), QStringLiteral("crop=1080:1920:0:0"));
        QVERIFY(!SessionOptions().toServerArgs(1, false).join(' ').contains(QStringLiteral("crop")));
        QVERIFY(o.toScrcpyCliArgs(QStringLiteral("ABC123"), false).contains(QStringLiteral("--crop=1080:1920:0:0")));
    }

    // The server args go through `adb shell` (PROTO §A.2): a crop that is not W:H:X:Y must never reach it.
    void crop_invalid_dropped()
    {
        for (const QString& bad : {QStringLiteral("1:1:0:0;reboot"), QStringLiteral("10:10:0 :0"), QStringLiteral("1:2:3"),
                                   QStringLiteral("a:b:c:d"), QStringLiteral("1:2:3:4:5"), QStringLiteral("$(id):1:1:1"),
                                   QStringLiteral(" 1:2:3:4"), QStringLiteral("1:2:3:4\n")}) {
            SessionOptions o;
            o.crop = bad;
            QVERIFY2(!SessionOptions::isValidCrop(bad), qPrintable(bad));
            QVERIFY2(!o.toServerArgs(1, false).join(' ').contains(QStringLiteral("crop")), qPrintable(bad));
            QVERIFY2(!o.toScrcpyCliArgs(QStringLiteral("ABC123"), false).join(' ').contains(QStringLiteral("--crop")),
                     qPrintable(bad));
        }
        QVERIFY(SessionOptions::isValidCrop(QStringLiteral("1080:1920:0:0")));
        QVERIFY(SessionOptions::isValidCrop(QStringLiteral("1:1:0:0")));
        QVERIFY(!SessionOptions::isValidCrop(QString()));
    }

    void crop_invalid_dropped_from_json()
    {
        SessionOptions base;
        base.crop = QStringLiteral("1:1:0:0");
        QCOMPARE(SessionOptions::fromJson(QJsonObject{{"crop", "1:1:0:0;reboot"}}, base).crop, QString());
        QCOMPARE(SessionOptions::fromJson(QJsonObject{{"crop", "10:20:30:40"}}, base).crop, QStringLiteral("10:20:30:40"));
        QCOMPARE(SessionOptions::fromJson(QJsonObject{{"crop", ""}}, base).crop, QString());
    }

    void shell_safe_values()
    {
        QVERIFY(SessionOptions::isShellSafe(QStringLiteral("1080:1920:0:0")));
        QVERIFY(SessionOptions::isShellSafe(QStringLiteral("h265")));
        const QString forbidden = QStringLiteral(";'\"*$?&`#\\|<>[]{}()!~\r\n ");
        for (const QChar c : forbidden)
            QVERIFY2(!SessionOptions::isShellSafe(QStringLiteral("1") + c + QStringLiteral("2")), qPrintable(QString(c)));
    }

    // Every server arg is key=value with a shell-safe value; the numeric keys are plain digits.
    void server_args_are_shell_safe_and_numeric()
    {
        SessionOptions o;
        o.codec = SessionOptions::Codec::H265;
        o.maxSize = 1440;
        o.bitrateMbps = 20;
        o.maxFps = 120;
        o.viewOnly = true;
        o.powerOffOnClose = true;
        o.clipboardAutosync = false;
        o.orientation = 90;
        o.crop = QStringLiteral("100:200:10:20");
        const QStringList args = o.toServerArgs(0xdeadbeef, true);
        QCOMPARE(args.size(), 15);
        static const QRegularExpression digits(QStringLiteral("^[0-9]+$"));
        for (const QString& arg : args) {
            const qsizetype eq = arg.indexOf(QLatin1Char('='));
            QVERIFY2(eq > 0, qPrintable(arg));
            const QString key = arg.left(eq), value = arg.mid(eq + 1);
            QVERIFY2(SessionOptions::isShellSafe(value), qPrintable(arg));
            if (key == QLatin1String("max_fps") || key == QLatin1String("video_bit_rate") || key == QLatin1String("max_size")
                || key == QLatin1String("capture_orientation"))
                QVERIFY2(digits.match(value).hasMatch(), qPrintable(arg));
        }
    }

    void power_off_after_everything()
    {
        SessionOptions o;
        o.powerOffOnClose = true;
        const QStringList args = o.toServerArgs(1, false);
        const qsizetype powerOff = args.indexOf(QStringLiteral("power_off_on_close=true"));
        QVERIFY(powerOff >= 0);
        QVERIFY(powerOff > args.indexOf(QStringLiteral("stay_awake=true")));
        QVERIFY(!SessionOptions().toServerArgs(1, false).join(' ').contains(QStringLiteral("power_off_on_close")));
    }

    void full_server_order()
    {
        SessionOptions o;
        o.codec = SessionOptions::Codec::AV1;
        o.maxSize = 720;
        o.bitrateMbps = 12;
        o.maxFps = 30;
        o.viewOnly = true;
        o.powerOffOnClose = true;
        o.clipboardAutosync = false;
        o.orientation = 270;
        o.crop = QStringLiteral("100:200:10:20");
        const QStringList expected{"scid=00000001",       "log_level=info",          "audio=false",
                                   "video_codec=av1",     "max_size=720",            "video_bit_rate=12000000",
                                   "max_fps=30",          "tunnel_forward=true",     "control=false",
                                   "show_touches=true",   "stay_awake=true",         "power_off_on_close=true",
                                   "clipboard_autosync=false", "capture_orientation=270", "crop=100:200:10:20"};
        QCOMPARE(o.toServerArgs(1, true), expected);
    }

    void cli_wireless()
    {
        const QStringList args = SessionOptions().toScrcpyCliArgs(QStringLiteral("192.168.1.5:5555"), false);
        QCOMPARE(args.value(0), QStringLiteral("--tcpip=192.168.1.5:5555"));
        const QStringList expected{"--tcpip=192.168.1.5:5555", "--no-audio", "--stay-awake", "--show-touches",
                                   "--turn-screen-off", "--video-bit-rate", "8M", "--max-size", "1080"};
        QCOMPARE(args, expected);
    }

    void cli_usb_force_wireless()
    {
        const QStringList args = SessionOptions().toScrcpyCliArgs(QStringLiteral("ABC123"), true);
        // The serial selects the USB device to switch: with a second device attached, a bare --tcpip
        // fails ("multiple devices") or switches the wrong one.
        QCOMPARE(args.mid(0, 3), (QStringList{QStringLiteral("--serial"), QStringLiteral("ABC123"), QStringLiteral("--tcpip")}));
    }

    void cli_usb_plain()
    {
        const QStringList args = SessionOptions().toScrcpyCliArgs(QStringLiteral("ABC123"), false);
        QCOMPARE(args.mid(0, 2), (QStringList{"--serial", "ABC123"}));
    }

    void cli_everything()
    {
        SessionOptions o;
        o.stayAwake = false;
        o.showTouches = false;
        o.turnScreenOff = false;
        o.bitrateMbps = 20;
        o.maxSize = 0;
        o.fullscreen = o.alwaysOnTop = o.borderless = true;
        o.viewOnly = true;
        o.keyboard = SessionOptions::Keyboard::Uhid;
        o.maxFps = 60;
        o.orientation = 180;
        o.crop = QStringLiteral("1:2:3:4");
        o.recordEnabled = true;
        o.recordPath = QStringLiteral("C:/r.mp4");
        const QStringList expected{"--serial",          "ABC123",           "--no-audio",
                                   "--video-bit-rate",  "20M",              "--fullscreen",
                                   "--always-on-top",   "--window-borderless", "--no-control",
                                   "--keyboard=uhid",   "--max-fps=60",     "--capture-orientation=180",
                                   "--crop=1:2:3:4",    "--record=C:/r.mp4"};
        QCOMPARE(o.toScrcpyCliArgs(QStringLiteral("ABC123"), false), expected);
    }

    // scrcpy refuses to start (cli.c: "Cannot request to ... if control is disabled") when --no-control
    // comes with --turn-screen-off, --stay-awake, --show-touches or --power-off-on-close.
    void cli_view_only_drops_control_dependent_flags()
    {
        SessionOptions o;   // defaults: stayAwake, showTouches, turnScreenOff on
        o.viewOnly = true;
        o.powerOffOnClose = true;
        const QStringList args = o.toScrcpyCliArgs(QStringLiteral("ABC123"), false);
        QVERIFY(args.contains(QStringLiteral("--no-control")));
        for (const char* flag : {"--turn-screen-off", "--stay-awake", "--show-touches", "--power-off-on-close"})
            QVERIFY2(!args.contains(QLatin1String(flag)), flag);
        o.viewOnly = false;
        const QStringList controlled = o.toScrcpyCliArgs(QStringLiteral("ABC123"), false);
        for (const char* flag : {"--turn-screen-off", "--stay-awake", "--show-touches", "--power-off-on-close"})
            QVERIFY2(controlled.contains(QLatin1String(flag)), flag);
    }

    void cli_video_codec()
    {
        SessionOptions o;
        QVERIFY(!o.toScrcpyCliArgs(QStringLiteral("ABC123"), false).join(' ').contains(QStringLiteral("--video-codec")));
        o.codec = SessionOptions::Codec::H265;
        QVERIFY(o.toScrcpyCliArgs(QStringLiteral("ABC123"), false).contains(QStringLiteral("--video-codec=h265")));
        o.codec = SessionOptions::Codec::AV1;
        QVERIFY(o.toScrcpyCliArgs(QStringLiteral("ABC123"), false).contains(QStringLiteral("--video-codec=av1")));
    }

    void cli_power_off_on_close()
    {
        SessionOptions o;
        QVERIFY(!o.toScrcpyCliArgs(QStringLiteral("ABC123"), false).contains(QStringLiteral("--power-off-on-close")));
        o.powerOffOnClose = true;
        QVERIFY(o.toScrcpyCliArgs(QStringLiteral("ABC123"), false).contains(QStringLiteral("--power-off-on-close")));
    }

    void cli_no_clipboard_autosync()
    {
        SessionOptions o;
        QVERIFY(!o.toScrcpyCliArgs(QStringLiteral("ABC123"), false).contains(QStringLiteral("--no-clipboard-autosync")));
        o.clipboardAutosync = false;
        QVERIFY(o.toScrcpyCliArgs(QStringLiteral("ABC123"), false).contains(QStringLiteral("--no-clipboard-autosync")));
    }

    void cli_record()
    {
        SessionOptions o;
        o.recordEnabled = true;
        o.recordPath = QStringLiteral("C:/x.mkv");
        QVERIFY(o.toScrcpyCliArgs(QStringLiteral("ABC123"), false).contains(QStringLiteral("--record=C:/x.mkv")));
        QVERIFY(!o.toScrcpyCliArgs(QStringLiteral("ABC123"), false).join(' ').contains(QStringLiteral("--record-format")));
        o.recordPath = QStringLiteral("C:/Clip.MP4");
        QVERIFY(o.toScrcpyCliArgs(QStringLiteral("ABC123"), false).contains(QStringLiteral("--record-format=mp4")));
        o.recordPath = QStringLiteral("C:/clip");
        QVERIFY(o.toScrcpyCliArgs(QStringLiteral("ABC123"), false).contains(QStringLiteral("--record-format=mkv")));
        o.recordEnabled = false;
        QVERIFY(!o.toScrcpyCliArgs(QStringLiteral("ABC123"), false).join(' ').contains(QStringLiteral("--record")));
    }

    void json_roundtrip()
    {
        SessionOptions o;
        o.codec = SessionOptions::Codec::H265;
        o.bitrateMbps = 16;
        o.maxSize = 1440;
        o.maxFps = 90;
        o.stayAwake = false;
        o.showTouches = false;
        o.turnScreenOff = false;
        o.viewOnly = true;
        o.keyboard = SessionOptions::Keyboard::Uhid;
        o.orientation = 270;
        o.crop = QStringLiteral("10:20:30:40");
        o.fullscreen = o.alwaysOnTop = o.borderless = true;
        o.autoReconnect = false;
        o.powerOffOnClose = true;
        o.clipboardAutosync = false;
        o.recordEnabled = true;
        o.recordPath = QStringLiteral("D:/clips/a.mkv");
        QVERIFY(!(o == SessionOptions()));
        QCOMPARE(SessionOptions::fromJson(o.toJson(), {}), o);
    }

    void json_keys_and_enum_strings()
    {
        SessionOptions o;
        o.codec = SessionOptions::Codec::AV1;
        o.keyboard = SessionOptions::Keyboard::Uhid;
        const QJsonObject j = o.toJson();
        QCOMPARE(j.size(), 21);   // one key per field
        QCOMPARE(j.value("codec").toString(), QStringLiteral("av1"));
        QCOMPARE(j.value("keyboard").toString(), QStringLiteral("uhid"));
        QCOMPARE(j.value("bitrateMbps").toInt(), 8);
        QCOMPARE(SessionOptions().toJson().value("codec").toString(), QStringLiteral("h264"));
        QCOMPARE(SessionOptions().toJson().value("keyboard").toString(), QStringLiteral("sdk"));
    }

    void json_sparse()
    {
        SessionOptions base;
        base.codec = SessionOptions::Codec::H265;
        base.crop = QStringLiteral("1:1:0:0");
        SessionOptions expected = base;
        expected.bitrateMbps = 3;
        QCOMPARE(SessionOptions::fromJson(QJsonObject{{"bitrateMbps", 3}}, base), expected);
        QCOMPARE(SessionOptions::fromJson(QJsonObject{}, base), base);
    }

    void json_wrong_types_keep_base()
    {
        SessionOptions base;
        base.maxSize = 720;
        const QJsonObject bad{{"maxSize", "big"}, {"stayAwake", 1}, {"crop", 5}, {"codec", "vp9"}, {"keyboard", true}};
        QCOMPARE(SessionOptions::fromJson(bad, base), base);
    }

    // A hand-edited or damaged file must not hand the server a value it rejects (it exits with an
    // exception): video_bit_rate is a Java int (bps), the others have fixed valid sets or signs.
    void json_out_of_range_numbers_keep_base()
    {
        SessionOptions base;
        base.bitrateMbps = 4;
        base.maxSize = 720;
        base.maxFps = 30;
        base.orientation = 90;
        for (const QJsonObject& bad : {QJsonObject{{"bitrateMbps", 0}}, QJsonObject{{"bitrateMbps", -8}},
                                       QJsonObject{{"bitrateMbps", 2148}}, QJsonObject{{"maxSize", -1}},
                                       QJsonObject{{"maxFps", -60}}, QJsonObject{{"orientation", 45}},
                                       QJsonObject{{"orientation", -90}}})
            QCOMPARE(SessionOptions::fromJson(bad, base), base);
        QCOMPARE(SessionOptions::fromJson(QJsonObject{{"bitrateMbps", 2147}}, base).bitrateMbps, 2147);
        QCOMPARE(SessionOptions::fromJson(QJsonObject{{"orientation", -1}}, base).orientation, -1);
        QCOMPARE(SessionOptions::fromJson(QJsonObject{{"orientation", 270}}, base).orientation, 270);
        QCOMPARE(SessionOptions::fromJson(QJsonObject{{"maxSize", 0}}, base).maxSize, 0);
        QCOMPARE(SessionOptions::fromJson(QJsonObject{{"maxFps", 0}}, base).maxFps, 0);
    }

    void is_wireless_serial()
    {
        QVERIFY(SessionOptions::isWirelessSerial(QStringLiteral("192.168.1.5:5555")));
        QVERIFY(SessionOptions::isWirelessSerial(QStringLiteral("10.0.0.1:37123")));
        QVERIFY(!SessionOptions::isWirelessSerial(QStringLiteral("ABC123")));
        QVERIFY(!SessionOptions::isWirelessSerial(QStringLiteral("192.168.1.5")));
        QVERIFY(!SessionOptions::isWirelessSerial(QStringLiteral("192.168.1.5:")));
        QVERIFY(!SessionOptions::isWirelessSerial(QStringLiteral("adb-ABC123-xyz._adb-tls-connect._tcp")));
        QVERIFY(!SessionOptions::isWirelessSerial(QStringLiteral("x192.168.1.5:5555")));
        QVERIFY(!SessionOptions::isWirelessSerial(QString()));
        // Anchored: PCRE's $ would also match before a trailing newline; \d would match non-ASCII digits.
        QVERIFY(!SessionOptions::isWirelessSerial(QStringLiteral("192.168.1.5:5555\n")));
        QVERIFY(!SessionOptions::isWirelessSerial(QStringLiteral("192.168.1.5:5555\r\n")));
        QVERIFY(!SessionOptions::isWirelessSerial(QStringLiteral("192.168.1.5:555\u0665")));   // Arabic-Indic 5
    }
    void audio_option()
    {
        SessionOptions o;
        QVERIFY(!o.audio);
        QVERIFY(o.toServerArgs(1, false).contains(QStringLiteral("audio=false")));
        QVERIFY(o.toScrcpyCliArgs(QStringLiteral("ABC123"), false).contains(QStringLiteral("--no-audio")));
        o.audio = true;
        const QStringList server = o.toServerArgs(1, false);
        QCOMPARE(server.at(2), QStringLiteral("audio_codec=opus"));   // where audio=false was
        SessionOptions raw = o;
        raw.audioRaw = true;   // set by the session, never saved
        QCOMPARE(raw.toServerArgs(1, false).at(2), QStringLiteral("audio_codec=raw"));
        QVERIFY(!raw.toJson().contains(QStringLiteral("audioRaw")));
        QVERIFY(!server.contains(QStringLiteral("audio=false")));
        QVERIFY(!o.toScrcpyCliArgs(QStringLiteral("ABC123"), false).contains(QStringLiteral("--no-audio")));
        QCOMPARE(o.toJson().value(QStringLiteral("audio")).toBool(), true);
        QCOMPARE(SessionOptions::fromJson(o.toJson(), SessionOptions{}), o);
        QVERIFY(!SessionOptions::fromJson(QJsonObject{}, SessionOptions{}).audio);
    }

    // Client-side only: never a server argument or a scrcpy CLI flag.
    void hw_decode_option()
    {
        SessionOptions o, plain;
        o.hwDecode = true;
        QCOMPARE(o.toServerArgs(1, false), plain.toServerArgs(1, false));
        QCOMPARE(o.toScrcpyCliArgs(QStringLiteral("ABC123"), false), plain.toScrcpyCliArgs(QStringLiteral("ABC123"), false));
        QCOMPARE(SessionOptions::fromJson(o.toJson(), SessionOptions{}), o);
        QVERIFY(!SessionOptions::fromJson(QJsonObject{}, SessionOptions{}).hwDecode);
    }
};

QTEST_MAIN(SessionOptionsTest)
#include "session_options_test.moc"
