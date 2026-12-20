#pragma once

#include <QString>
#include <QtGlobal>

namespace sp::ui {

struct KeyMapping {
    qint32 keycode = 0;       // AKEYCODE_*, 0 = nothing to send
    bool isTextKey = false;   // send INJECT_TEXT with QKeyEvent::text() instead of a key event
};

// Qt key -> scrcpy SDK injection in MIXED mode (RENDER §3.4): letters, space and the special
// table (Enter, arrows, modifiers, ...) -> raw keycode; printable non-letters -> text, except
// with Ctrl/Meta held (a chord), where digits and punctuation go raw. Windows AltGr (Ctrl+Alt
// with printable text) is typing, so it is text, and so is an accented letter composed with a
// dead key (Qt reports the base letter's key). Unmapped -> {0, false}.
KeyMapping mapKey(int qtKey, Qt::KeyboardModifiers mods, const QString& text);

// Android meta state: generic bits plus the Left variants (Qt does not tell left from right),
// and CAPS_LOCK_ON when `capsLock` (Qt has no lock state in modifiers(): see hostCapsLockOn()).
// The device types a raw letter from it, so a host CapsLock must reach it to give capitals.
qint32 metaState(Qt::KeyboardModifiers mods, bool capsLock = false);

} // namespace sp::ui
