#pragma once

// scrcpy 3.3.4 wire constants. Section refs (PROTO §x) = docs/research/scrcpy-protocol-3.3.4.md.
// Every multi-byte integer on the wire is big-endian.

#include <QString>
#include <QtGlobal>

namespace sp::proto {

// Codec ids, u32 BE = 4 ASCII bytes (PROTO §C.3); 0/1 are the device's "disabled"/"error" replies.
inline constexpr quint32 kCodecH264 = 0x68323634, kCodecH265 = 0x68323635, kCodecAV1 = 0x00617631,
                         kCodecOpus = 0x6f707573, kCodecAAC = 0x00616163, kCodecFlac = 0x666c6163, kCodecRaw = 0x00726177,
                         kCodecDisabled = 0, kCodecError = 1;

// Frame header pts_and_flags word (PROTO §D).
inline constexpr quint64 kFlagConfig = 1ull << 63, kFlagKeyFrame = 1ull << 62, kPtsMask = (1ull << 62) - 1;

// Fixed sizes (PROTO §C.1, §C.2, §D).
inline constexpr int kDeviceNameLen = 64, kCodecMetaLen = 12, kFrameHeaderLen = 12;

// Local port range for the adb tunnel.
inline constexpr int kPortFirst = 27183, kPortLast = 27199;

// Control message limits (PROTO §E).
inline constexpr quint32 kControlMsgMaxSize = 1 << 18, kInjectTextMaxLen = 300, kClipboardTextMaxLen = (1 << 18) - 14;

// Control message type byte (PROTO §E.0).
enum class ControlType : quint8 { InjectKeycode=0, InjectText=1, InjectTouch=2, InjectScroll=3, BackOrScreenOn=4,
    ExpandNotificationPanel=5, ExpandSettingsPanel=6, CollapsePanels=7, GetClipboard=8, SetClipboard=9,
    SetDisplayPower=10, RotateDevice=11, UhidCreate=12, UhidInput=13, UhidDestroy=14, OpenHardKeyboardSettings=15,
    StartApp=16, ResetVideo=17 };

// Device -> client message type byte (PROTO §F).
enum class DeviceMsgType : quint8 { Clipboard=0, AckClipboard=1, UhidOutput=2 };

enum class KeyAction : quint8 { Down=0, Up=1 };                                    // PROTO §E.1
enum class MotionAction : quint8 { Down=0, Up=1, Move=2, Cancel=3, HoverMove=7 };   // PROTO §E.21
enum class CopyKey : quint8 { None=0, Copy=1, Cut=2 };                              // PROTO §E.9

// Pointer ids (PROTO §G.1): -1 mouse, -2 mouse-as-finger, -3 pinch/rotate virtual finger.
inline constexpr quint64 kPointerMouse = ~0ull, kPointerGenericFinger = ~0ull - 1, kPointerVirtualFinger = ~0ull - 2;

// MotionEvent.BUTTON_* (PROTO §E.3).
inline constexpr qint32 kButtonPrimary=1, kButtonSecondary=2, kButtonTertiary=4, kButtonBack=8, kButtonForward=16;

// Android AKEYCODE_* (PROTO §E.19).
namespace akey { inline constexpr qint32 Unknown=0, Home=3, Back=4, Digit0=7 /*…Digit9=16*/, DpadUp=19, DpadDown=20, DpadLeft=21, DpadRight=22, DpadCenter=23,
    VolumeUp=24, VolumeDown=25, Power=26, A=29 /*…Z=54*/, Comma=55, Period=56, AltLeft=57, AltRight=58, ShiftLeft=59, ShiftRight=60,
    Tab=61, Space=62, Enter=66, Del=67, Grave=68, Minus=69, Equals=70, LeftBracket=71, RightBracket=72, Backslash=73, Semicolon=74,
    Apostrophe=75, Slash=76, At=77, Plus=81, Menu=82, Search=84, PageUp=92, PageDown=93, Escape=111, ForwardDel=112,
    CtrlLeft=113, CtrlRight=114, MetaLeft=117, MetaRight=118, MoveHome=122, MoveEnd=123, Insert=124, Numpad0=144 /*…Numpad9=153*/,
    NumpadEnter=160, AppSwitch=187, Sleep=223, Wakeup=224, Cut=277, Copy=278, Paste=279; }

// Android META_* flags (PROTO §E.20).
namespace ameta { inline constexpr qint32 ShiftOn=0x1, AltOn=0x2, SymOn=0x4, FunctionOn=0x8, AltLeftOn=0x10, AltRightOn=0x20, ShiftLeftOn=0x40,
    ShiftRightOn=0x80, CtrlOn=0x1000, CtrlLeftOn=0x2000, CtrlRightOn=0x4000, MetaOn=0x10000, MetaLeftOn=0x20000, MetaRightOn=0x40000,
    CapsLockOn=0x100000, NumLockOn=0x200000, ScrollLockOn=0x400000; }

// "h264", "h265", "av1", "opus", "aac", "flac", "raw", "disabled", "error", else "unknown(0x%08x)".
QString codecName(quint32 id);

// Device-side abstract socket name, "scrcpy_%08x" (PROTO §B.1).
QString socketName(quint32 scid);

} // namespace sp::proto
