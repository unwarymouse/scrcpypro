#pragma once

#include <QByteArray>
#include <QtGlobal>

#include <array>

namespace sp {

// State of the simulated USB keyboard behind "Physical Keyboard (UHID)": which keys are down, as
// USB HID keyboard usages (page 0x07: 0x04 = A ... 0x65 = Application, 0xE0-0xE7 = modifiers),
// and the 8-byte boot-keyboard input report for it: [modifier bits][0][up to 6 usages].
// More than 6 keys down reports ErrorRollOver (six 0x01), as a real keyboard does.
class HidKeyboard {
public:
    static constexpr quint16 kId = 1;            // UHID device id, as stock scrcpy
    static constexpr quint8 kMaxUsage = 0x65;    // highest non-modifier usage in the descriptor
    static constexpr quint8 kCapsLock = 0x39;
    static constexpr quint8 kNumLock = 0x53;

    static QByteArray reportDescriptor();
    static bool isSupported(quint8 usage);       // a key the descriptor can report

    // True when the state changed (false: unsupported usage, or already in that state).
    bool set(quint8 usage, bool down);
    bool releaseAll();                           // true when anything was down
    QByteArray report() const;

private:
    quint8 m_modifiers = 0;                      // bit n = usage 0xE0 + n
    std::array<bool, kMaxUsage + 1> m_keys{};
};

} // namespace sp
