#pragma once

#include <QJsonObject>
#include <QString>
#include <QStringList>

namespace sp {

// The single description of a mirroring session's options. The server deployer, the external-scrcpy
// launcher, the sidebar and the device store all consume it.
struct SessionOptions {
    enum class Codec { H264, H265, AV1 };
    enum class Keyboard { Sdk, Uhid };

    Codec codec = Codec::H264;
    int bitrateMbps = 8;            // 1..20 in the UI; server gets bps
    int maxSize = 1080;             // 0 = no limit; UI choices 0/480/720/1080/1440/2160
    int maxFps = 0;                 // 0 = unlimited
    bool stayAwake = true, showTouches = true, turnScreenOff = true;   // turnScreenOff is CLIENT-side: SET_DISPLAY_POWER(false) after connect (PROTO §E.11); CLI: --turn-screen-off
    bool viewOnly = false;          // server control=false; CLI --no-control
    bool hwDecode = false;          // CLIENT-side, tabs only: decode on the GPU when possible (Decoder::open)
    bool audio = false;             // forward the device's audio (Android 11+): server audio_codec=opus instead of audio=false; CLI: no --no-audio
    bool audioRaw = false;          // with `audio`, tabs only: uncompressed sound (server audio_codec=raw). Not saved: the
                                    // session sets it when this build has no Opus decoder
    Keyboard keyboard = Keyboard::Sdk;   // CLI --keyboard=uhid
    int orientation = -1;           // -1 default; 0/90/180/270 -> server capture_orientation=<n>, CLI --capture-orientation=<n>
    QString crop;                   // "W:H:X:Y" or empty; anything else counts as empty (isValidCrop)
    bool fullscreen = false, alwaysOnTop = false, borderless = false;   // external mode only
    bool autoReconnect = true;      // client-side
    bool powerOffOnClose = false, clipboardAutosync = true;
    bool recordEnabled = false;
    QString recordPath;             // CLI --record=<path>; native recorder is phase 4

    // Server key=value list in this exact order (PROTO §A.2-A.4): scid, log_level, audio=false (or audio_codec=opus|raw with `audio`), [video_codec], [max_size],
    // [video_bit_rate], [max_fps], [tunnel_forward=true], [control=false], [show_touches=true], [stay_awake=true],
    // [power_off_on_close=true], [clipboard_autosync=false], [capture_orientation=N], [crop=...]. Keys whose value equals the
    // server default are omitted except audio=false. An invalid crop is omitted; so is (release) / asserts (debug)
    // any value that is not isShellSafe().
    QStringList toServerArgs(quint32 scid, bool tunnelForward) const;
    // scrcpy CLI (mirrors the Python _build_scrcpy_cmd): "--tcpip=<serial>" for ip:port serials, "--serial <serial> --tcpip" for a
    // USB serial + forceWireless, else "--serial <serial>"; then --no-audio (unless `audio`) --video-codec=<h265|av1> --stay-awake --show-touches
    // --turn-screen-off --video-bit-rate <N>M --max-size <n> --fullscreen --always-on-top --window-borderless --no-control
    // --keyboard=uhid --power-off-on-close --no-clipboard-autosync --max-fps=<n> --capture-orientation=<n> --crop=<c>
    // --record=<path>. With viewOnly the four control-dependent flags (--stay-awake, --show-touches, --turn-screen-off,
    // --power-off-on-close) are left out: scrcpy refuses to start when --no-control comes with any of them.
    QStringList toScrcpyCliArgs(const QString& serial, bool forceWireless) const;
    QJsonObject toJson() const;                                   // every field, stable key names (camelCase as above)
    static SessionOptions fromJson(const QJsonObject& o, const SessionOptions& base);   // sparse: missing keys keep `base`
    static bool isWirelessSerial(const QString& serial);          // \A[0-9]+(\.[0-9]+){3}:[0-9]+\z (ASCII, no trailing newline)
    // ^\d+:\d+:\d+:\d+$ (W:H:X:Y). Anything else is treated as "no crop": the value reaches `adb shell` (PROTO §A.2).
    static bool isValidCrop(const QString& crop);
    // No space and none of ;'"*$?&`#\|<>[]{}()!~ CR LF: a server option value passed through `adb shell` (PROTO §A.2).
    static bool isShellSafe(const QString& value);
    bool operator==(const SessionOptions&) const = default;
};

} // namespace sp
