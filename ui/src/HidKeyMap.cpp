#include "sp/ui/HidKeyMap.h"

#include "sp/input/HidKeyboard.h"

#include <QKeyEvent>

#ifdef Q_OS_WIN
#include <qt_windows.h>
#endif

namespace sp::ui {

namespace {

// Scan code set 1 make codes 0x00-0x58; Linux evdev key codes use the same numbers in this range.
constexpr quint8 kBase[] = {
    0x00, 0x29, 0x1E, 0x1F, 0x20, 0x21, 0x22, 0x23,   // 00: -, Esc, 1-6
    0x24, 0x25, 0x26, 0x27, 0x2D, 0x2E, 0x2A, 0x2B,   // 08: 7-0, -, =, Backspace, Tab
    0x14, 0x1A, 0x08, 0x15, 0x17, 0x1C, 0x18, 0x0C,   // 10: Q W E R T Y U I
    0x12, 0x13, 0x2F, 0x30, 0x28, 0xE0, 0x04, 0x16,   // 18: O P [ ] Enter LCtrl A S
    0x07, 0x09, 0x0A, 0x0B, 0x0D, 0x0E, 0x0F, 0x33,   // 20: D F G H J K L ;
    0x34, 0x35, 0xE1, 0x31, 0x1D, 0x1B, 0x06, 0x19,   // 28: ' ` LShift \ Z X C V
    0x05, 0x11, 0x10, 0x36, 0x37, 0x38, 0xE5, 0x55,   // 30: B N M , . / RShift KP*
    0xE2, 0x2C, 0x39, 0x3A, 0x3B, 0x3C, 0x3D, 0x3E,   // 38: LAlt Space CapsLock F1-F5
    0x3F, 0x40, 0x41, 0x42, 0x43, 0x53, 0x47, 0x5F,   // 40: F6-F10 NumLock ScrollLock KP7
    0x60, 0x61, 0x56, 0x5C, 0x5D, 0x5E, 0x57, 0x59,   // 48: KP8 KP9 KP- KP4 KP5 KP6 KP+ KP1
    0x5A, 0x5B, 0x62, 0x63, 0x00, 0x00, 0x64, 0x44,   // 50: KP2 KP3 KP0 KP. - - NonUS\ F11
    0x45,                                             // 58: F12
};

quint8 base(quint32 code)
{
    return code < sizeof kBase ? kBase[code] : quint8(0);
}

} // namespace

quint8 hidUsageFromSet1(quint32 scanCode)
{
    switch (scanCode) {
    case 0x045: return 0x48;   // Pause (NumLock is the extended one on Windows)
    case 0x145: return 0x53;   // NumLock
    case 0x11C: return 0x58;   // keypad Enter
    case 0x11D: return 0xE4;   // right Ctrl
    case 0x135: return 0x54;   // keypad /
    case 0x137: return 0x46;   // PrintScreen
    case 0x138: return 0xE6;   // right Alt
    case 0x147: return 0x4A;   // Home
    case 0x148: return 0x52;   // Up
    case 0x149: return 0x4B;   // PageUp
    case 0x14B: return 0x50;   // Left
    case 0x14D: return 0x4F;   // Right
    case 0x14F: return 0x4D;   // End
    case 0x150: return 0x51;   // Down
    case 0x151: return 0x4E;   // PageDown
    case 0x152: return 0x49;   // Insert
    case 0x153: return 0x4C;   // Delete
    case 0x15B: return 0xE3;   // left Windows
    case 0x15C: return 0xE7;   // right Windows
    case 0x15D: return 0x65;   // Menu
    default: break;
    }
    return scanCode < 0x100 ? base(scanCode) : quint8(0);
}

quint8 hidUsageFromEvdev(quint32 evdevCode)
{
    switch (evdevCode) {
    case 96: return 0x58;    // KEY_KPENTER
    case 97: return 0xE4;    // KEY_RIGHTCTRL
    case 98: return 0x54;    // KEY_KPSLASH
    case 99: return 0x46;    // KEY_SYSRQ
    case 100: return 0xE6;   // KEY_RIGHTALT
    case 102: return 0x4A;   // KEY_HOME
    case 103: return 0x52;   // KEY_UP
    case 104: return 0x4B;   // KEY_PAGEUP
    case 105: return 0x50;   // KEY_LEFT
    case 106: return 0x4F;   // KEY_RIGHT
    case 107: return 0x4D;   // KEY_END
    case 108: return 0x51;   // KEY_DOWN
    case 109: return 0x4E;   // KEY_PAGEDOWN
    case 110: return 0x49;   // KEY_INSERT
    case 111: return 0x4C;   // KEY_DELETE
    case 119: return 0x48;   // KEY_PAUSE
    case 125: return 0xE3;   // KEY_LEFTMETA
    case 126: return 0xE7;   // KEY_RIGHTMETA
    case 127: return 0x65;   // KEY_COMPOSE (Menu)
    default: break;
    }
    return base(evdevCode);
}

quint8 hidUsageFromQtKey(int key)
{
    if (key >= Qt::Key_A && key <= Qt::Key_Z)
        return quint8(0x04 + (key - Qt::Key_A));
    if (key >= Qt::Key_1 && key <= Qt::Key_9)
        return quint8(0x1E + (key - Qt::Key_1));
    if (key >= Qt::Key_F1 && key <= Qt::Key_F12)
        return quint8(0x3A + (key - Qt::Key_F1));
    switch (key) {
    case Qt::Key_0: return 0x27;
    case Qt::Key_Return:
    case Qt::Key_Enter: return 0x28;
    case Qt::Key_Escape: return 0x29;
    case Qt::Key_Backspace: return 0x2A;
    case Qt::Key_Tab:
    case Qt::Key_Backtab: return 0x2B;
    case Qt::Key_Space: return 0x2C;
    case Qt::Key_Minus: return 0x2D;
    case Qt::Key_Equal: return 0x2E;
    case Qt::Key_BracketLeft: return 0x2F;
    case Qt::Key_BracketRight: return 0x30;
    case Qt::Key_Backslash: return 0x31;
    case Qt::Key_Semicolon: return 0x33;
    case Qt::Key_Apostrophe: return 0x34;
    case Qt::Key_QuoteLeft: return 0x35;
    case Qt::Key_Comma: return 0x36;
    case Qt::Key_Period: return 0x37;
    case Qt::Key_Slash: return 0x38;
    case Qt::Key_CapsLock: return 0x39;
    case Qt::Key_Print: return 0x46;
    case Qt::Key_ScrollLock: return 0x47;
    case Qt::Key_Pause: return 0x48;
    case Qt::Key_Insert: return 0x49;
    case Qt::Key_Home: return 0x4A;
    case Qt::Key_PageUp: return 0x4B;
    case Qt::Key_Delete: return 0x4C;
    case Qt::Key_End: return 0x4D;
    case Qt::Key_PageDown: return 0x4E;
    case Qt::Key_Right: return 0x4F;
    case Qt::Key_Left: return 0x50;
    case Qt::Key_Down: return 0x51;
    case Qt::Key_Up: return 0x52;
    case Qt::Key_NumLock: return 0x53;
    case Qt::Key_Menu: return 0x65;
    case Qt::Key_Control: return 0xE0;
    case Qt::Key_Shift: return 0xE1;
    case Qt::Key_Alt: return 0xE2;
    case Qt::Key_Meta: return 0xE3;
    case Qt::Key_AltGr: return 0xE6;
    default: return 0;
    }
}

quint8 hidUsage(const QKeyEvent* e)
{
    quint8 usage = 0;
    const quint32 scan = e->nativeScanCode();
#if defined(Q_OS_WIN)
    if (scan)
        usage = hidUsageFromSet1(scan);
#elif defined(Q_OS_LINUX)
    if (scan > 8)
        usage = hidUsageFromEvdev(scan - 8);
#else
    Q_UNUSED(scan);
#endif
    return usage ? usage : hidUsageFromQtKey(e->key());
}

QList<quint8> hostLockKeysOn()
{
    QList<quint8> on;
#ifdef Q_OS_WIN
    if (::GetKeyState(VK_CAPITAL) & 1)
        on.append(HidKeyboard::kCapsLock);
    if (::GetKeyState(VK_NUMLOCK) & 1)
        on.append(HidKeyboard::kNumLock);
#endif
    return on;
}

bool hostCapsLockOn()
{
    return hostLockKeysOn().contains(HidKeyboard::kCapsLock);
}

} // namespace sp::ui
