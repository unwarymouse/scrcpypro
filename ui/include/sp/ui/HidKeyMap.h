#pragma once

#include <QList>
#include <QtGlobal>

class QKeyEvent;

namespace sp::ui {

// Key event -> USB HID keyboard usage (page 0x07) for the UHID keyboard, 0 = no such key.
// The physical key decides (the device applies its own layout), so the platform scan code is
// used where Qt has one: PC scan code set 1 on Windows (bit 0x100 = extended), evdev code + 8 on
// Linux (X11 and Wayland). Without one (macOS, synthetic events) the Qt key is mapped as on a US
// layout.
quint8 hidUsage(const QKeyEvent* e);

quint8 hidUsageFromSet1(quint32 scanCode);    // Windows nativeScanCode
quint8 hidUsageFromEvdev(quint32 evdevCode);  // Linux nativeScanCode - 8
quint8 hidUsageFromQtKey(int qtKey);

// Lock keys that are on at the host right now (CapsLock, NumLock usages), so that a new device
// keyboard, which starts with both off, can be brought in line. Empty where Qt cannot tell
// (everything but Windows).
QList<quint8> hostLockKeysOn();
bool hostCapsLockOn();   // CapsLock in hostLockKeysOn()

} // namespace sp::ui
