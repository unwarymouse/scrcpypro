#include "sp/SessionOptions.h"

#include <QFileInfo>
#include <QJsonValue>
#include <QRegularExpression>

#include <algorithm>
#include <limits>
#include <utility>

namespace sp {

namespace {

constexpr int kServerDefaultBitrateMbps = 8;   // server video_bit_rate default is 8000000 bps (PROTO §A.3)

QString codecName(SessionOptions::Codec c)
{
    switch (c) {
    case SessionOptions::Codec::H265: return QStringLiteral("h265");
    case SessionOptions::Codec::AV1: return QStringLiteral("av1");
    case SessionOptions::Codec::H264: break;
    }
    return QStringLiteral("h264");
}

QString keyboardName(SessionOptions::Keyboard k)
{
    return k == SessionOptions::Keyboard::Uhid ? QStringLiteral("uhid") : QStringLiteral("sdk");
}

// Only a whole number in [min, max]; anything else keeps `out`.
void readInt(const QJsonObject& o, const char* key, int& out, int min = std::numeric_limits<int>::min(),
             int max = std::numeric_limits<int>::max())
{
    const QJsonValue v = o.value(QLatin1String(key));
    if (!v.isDouble())
        return;
    const int i = v.toInt(out);
    if (i == v.toDouble() && i >= min && i <= max)
        out = i;
}

void readBool(const QJsonObject& o, const char* key, bool& out)
{
    const QJsonValue v = o.value(QLatin1String(key));
    if (v.isBool())
        out = v.toBool();
}

void readString(const QJsonObject& o, const char* key, QString& out)
{
    const QJsonValue v = o.value(QLatin1String(key));
    if (v.isString())
        out = v.toString();
}

} // namespace

QStringList SessionOptions::toServerArgs(quint32 scid, bool tunnelForward) const
{
    QStringList args{
        QStringLiteral("scid=%1").arg(scid, 8, 16, QLatin1Char('0')),
        QStringLiteral("log_level=info"),
        // The server default is audio=true with opus. Without audio it must be told, or it waits for an audio
        // socket nobody opens. With audio the codec is always named: opus, or raw PCM for a build without an
        // Opus decoder.
        !audio ? QStringLiteral("audio=false") : audioRaw ? QStringLiteral("audio_codec=raw") : QStringLiteral("audio_codec=opus"),
    };
    if (codec != Codec::H264)
        args << QStringLiteral("video_codec=") + codecName(codec);
    if (maxSize != 0)
        args << QStringLiteral("max_size=%1").arg(maxSize);
    if (bitrateMbps != kServerDefaultBitrateMbps)
        args << QStringLiteral("video_bit_rate=%1").arg(qint64(bitrateMbps) * 1000000);
    if (maxFps != 0)
        args << QStringLiteral("max_fps=%1").arg(maxFps);
    if (tunnelForward)
        args << QStringLiteral("tunnel_forward=true");
    if (viewOnly)
        args << QStringLiteral("control=false");
    if (showTouches)
        args << QStringLiteral("show_touches=true");
    if (stayAwake)
        args << QStringLiteral("stay_awake=true");
    // Must follow any audio_encoder key: the server's audio_encoder case falls through into this one (PROTO §A.4 note 3).
    if (powerOffOnClose)
        args << QStringLiteral("power_off_on_close=true");
    if (!clipboardAutosync)
        args << QStringLiteral("clipboard_autosync=false");
    if (orientation != -1)
        args << QStringLiteral("capture_orientation=%1").arg(orientation);
    if (isValidCrop(crop))
        args << QStringLiteral("crop=") + crop;
    // turnScreenOff is deliberately absent: it is not a server option; the client sends SET_DISPLAY_POWER after connect.

    // Defence in depth: the list reaches `adb shell` (PROTO §A.2). A value with a shell metacharacter is a bug.
    QStringList safe;
    for (const QString& arg : std::as_const(args)) {
        const bool ok = isShellSafe(arg.section(QLatin1Char('='), 1));
        Q_ASSERT_X(ok, "SessionOptions::toServerArgs", qPrintable(arg));
        if (ok)
            safe << arg;   // release builds drop it
    }
    return safe;
}

QStringList SessionOptions::toScrcpyCliArgs(const QString& serial, bool forceWireless) const
{
    QStringList args;
    if (isWirelessSerial(serial))
        args << QStringLiteral("--tcpip=") + serial;
    else if (forceWireless)   // the serial picks the USB device to switch; without it scrcpy refuses two devices
        args << QStringLiteral("--serial") << serial << QStringLiteral("--tcpip");
    else
        args << QStringLiteral("--serial") << serial;

    if (!audio)
        args << QStringLiteral("--no-audio");
    if (codec != Codec::H264)
        args << QStringLiteral("--video-codec=") + codecName(codec);
    // scrcpy refuses to start when --no-control comes with any of these four (cli.c: "Cannot request
    // to ... if control is disabled"): they all act through the control channel.
    const bool control = !viewOnly;
    if (control && stayAwake)
        args << QStringLiteral("--stay-awake");
    if (control && showTouches)
        args << QStringLiteral("--show-touches");
    if (control && turnScreenOff)
        args << QStringLiteral("--turn-screen-off");
    args << QStringLiteral("--video-bit-rate") << QStringLiteral("%1M").arg(bitrateMbps);
    if (maxSize != 0)
        args << QStringLiteral("--max-size") << QString::number(maxSize);
    if (fullscreen)
        args << QStringLiteral("--fullscreen");
    if (alwaysOnTop)
        args << QStringLiteral("--always-on-top");
    if (borderless)
        args << QStringLiteral("--window-borderless");
    if (viewOnly)
        args << QStringLiteral("--no-control");
    if (keyboard == Keyboard::Uhid)
        args << QStringLiteral("--keyboard=uhid");
    if (control && powerOffOnClose)
        args << QStringLiteral("--power-off-on-close");
    if (!clipboardAutosync)
        args << QStringLiteral("--no-clipboard-autosync");
    if (maxFps != 0)
        args << QStringLiteral("--max-fps=%1").arg(maxFps);
    if (orientation != -1)
        args << QStringLiteral("--capture-orientation=%1").arg(orientation);
    if (isValidCrop(crop))
        args << QStringLiteral("--crop=") + crop;
    if (recordEnabled && !recordPath.isEmpty()) {
        args << QStringLiteral("--record=") + recordPath;
        // scrcpy tells the format from a lower-case extension only and quits without one.
        static const QStringList known{QStringLiteral("mp4"), QStringLiteral("mkv"), QStringLiteral("m4a"),
                                       QStringLiteral("mka"), QStringLiteral("opus"), QStringLiteral("aac"),
                                       QStringLiteral("flac"), QStringLiteral("wav")};
        const QString suffix = QFileInfo(recordPath).suffix();
        if (!known.contains(suffix))
            args << (suffix.compare(QLatin1String("mp4"), Qt::CaseInsensitive) == 0 ? QStringLiteral("--record-format=mp4")
                                                                                   : QStringLiteral("--record-format=mkv"));
    }
    return args;
}

QJsonObject SessionOptions::toJson() const
{
    return QJsonObject{
        {QStringLiteral("codec"), codecName(codec)},
        {QStringLiteral("bitrateMbps"), bitrateMbps},
        {QStringLiteral("maxSize"), maxSize},
        {QStringLiteral("maxFps"), maxFps},
        {QStringLiteral("stayAwake"), stayAwake},
        {QStringLiteral("showTouches"), showTouches},
        {QStringLiteral("turnScreenOff"), turnScreenOff},
        {QStringLiteral("viewOnly"), viewOnly},
        {QStringLiteral("audio"), audio},
        {QStringLiteral("hwDecode"), hwDecode},
        {QStringLiteral("keyboard"), keyboardName(keyboard)},
        {QStringLiteral("orientation"), orientation},
        {QStringLiteral("crop"), crop},
        {QStringLiteral("fullscreen"), fullscreen},
        {QStringLiteral("alwaysOnTop"), alwaysOnTop},
        {QStringLiteral("borderless"), borderless},
        {QStringLiteral("autoReconnect"), autoReconnect},
        {QStringLiteral("powerOffOnClose"), powerOffOnClose},
        {QStringLiteral("clipboardAutosync"), clipboardAutosync},
        {QStringLiteral("recordEnabled"), recordEnabled},
        {QStringLiteral("recordPath"), recordPath},
    };
}

SessionOptions SessionOptions::fromJson(const QJsonObject& o, const SessionOptions& base)
{
    SessionOptions s = base;

    const QString codec = o.value(QLatin1String("codec")).toString();
    for (const Codec c : {Codec::H264, Codec::H265, Codec::AV1}) {
        if (codec == codecName(c))
            s.codec = c;
    }
    const QString keyboard = o.value(QLatin1String("keyboard")).toString();
    for (const Keyboard k : {Keyboard::Sdk, Keyboard::Uhid}) {
        if (keyboard == keyboardName(k))
            s.keyboard = k;
    }

    // The server parses video_bit_rate (bps) as a Java int and throws on anything larger.
    readInt(o, "bitrateMbps", s.bitrateMbps, 1, std::numeric_limits<qint32>::max() / 1000000);
    readInt(o, "maxSize", s.maxSize, 0);
    readInt(o, "maxFps", s.maxFps, 0);
    readBool(o, "stayAwake", s.stayAwake);
    readBool(o, "showTouches", s.showTouches);
    readBool(o, "turnScreenOff", s.turnScreenOff);
    readBool(o, "viewOnly", s.viewOnly);
    readBool(o, "audio", s.audio);
    readBool(o, "hwDecode", s.hwDecode);
    int orientation = s.orientation;
    readInt(o, "orientation", orientation);
    if (orientation == -1 || orientation == 0 || orientation == 90 || orientation == 180 || orientation == 270)
        s.orientation = orientation;   // anything else makes the server refuse to start
    readString(o, "crop", s.crop);
    if (!s.crop.isEmpty() && !isValidCrop(s.crop))
        s.crop.clear();   // never keep a crop that could reach `adb shell` unchecked
    readBool(o, "fullscreen", s.fullscreen);
    readBool(o, "alwaysOnTop", s.alwaysOnTop);
    readBool(o, "borderless", s.borderless);
    readBool(o, "autoReconnect", s.autoReconnect);
    readBool(o, "powerOffOnClose", s.powerOffOnClose);
    readBool(o, "clipboardAutosync", s.clipboardAutosync);
    readBool(o, "recordEnabled", s.recordEnabled);
    readString(o, "recordPath", s.recordPath);
    return s;
}

bool SessionOptions::isWirelessSerial(const QString& serial)
{
    // anchoredPattern (\A...\z): a plain $ also matches before a trailing newline. [0-9], not \d,
    // which matches any Unicode digit.
    static const QRegularExpression re(
        QRegularExpression::anchoredPattern(QStringLiteral(R"([0-9]+\.[0-9]+\.[0-9]+\.[0-9]+:[0-9]+)")));
    return re.match(serial).hasMatch();
}

bool SessionOptions::isValidCrop(const QString& crop)
{
    static const QRegularExpression re(QStringLiteral(R"(^\d+:\d+:\d+:\d+$)"));
    // The character check as well: PCRE's $ also matches before a trailing newline, and \d matches non-ASCII digits.
    if (!re.match(crop).hasMatch())
        return false;
    return std::all_of(crop.cbegin(), crop.cend(),
                       [](QChar c) { return c == QLatin1Char(':') || (c >= QLatin1Char('0') && c <= QLatin1Char('9')); });
}

bool SessionOptions::isShellSafe(const QString& value)
{
    static const QString forbidden = QStringLiteral(" \t;'\"*$?&`#\\|<>[]{}()!~\r\n");
    return std::none_of(value.cbegin(), value.cend(), [](QChar c) { return forbidden.contains(c); });
}

} // namespace sp
