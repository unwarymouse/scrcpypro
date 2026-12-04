#include "sp/input/HidKeyboard.h"

namespace sp {

namespace {

constexpr quint8 kFirstModifier = 0xE0;
constexpr quint8 kLastModifier = 0xE7;
constexpr int kReportKeys = 6;
constexpr char kRollOver = 0x01;

// The USB boot keyboard: 8 modifier bits, a reserved byte, 5 LED output bits, 6 key usages.
constexpr unsigned char kDescriptor[] = {
    0x05, 0x01,   // Usage Page (Generic Desktop)
    0x09, 0x06,   // Usage (Keyboard)
    0xA1, 0x01,   // Collection (Application)
    0x05, 0x07,   //   Usage Page (Keyboard)
    0x19, 0xE0,   //   Usage Minimum (Left Control)
    0x29, 0xE7,   //   Usage Maximum (Right GUI)
    0x15, 0x00,   //   Logical Minimum (0)
    0x25, 0x01,   //   Logical Maximum (1)
    0x75, 0x01,   //   Report Size (1)
    0x95, 0x08,   //   Report Count (8)
    0x81, 0x02,   //   Input (Data, Variable, Absolute): modifiers
    0x75, 0x08,   //   Report Size (8)
    0x95, 0x01,   //   Report Count (1)
    0x81, 0x01,   //   Input (Constant): reserved
    0x05, 0x08,   //   Usage Page (LEDs)
    0x19, 0x01,   //   Usage Minimum (Num Lock)
    0x29, 0x05,   //   Usage Maximum (Kana)
    0x75, 0x01,   //   Report Size (1)
    0x95, 0x05,   //   Report Count (5)
    0x91, 0x02,   //   Output (Data, Variable, Absolute): LEDs
    0x75, 0x03,   //   Report Size (3)
    0x95, 0x01,   //   Report Count (1)
    0x91, 0x01,   //   Output (Constant): padding
    0x05, 0x07,   //   Usage Page (Keyboard)
    0x19, 0x00,   //   Usage Minimum (0)
    0x29, HidKeyboard::kMaxUsage,   //   Usage Maximum
    0x15, 0x00,   //   Logical Minimum (0)
    0x25, HidKeyboard::kMaxUsage,   //   Logical Maximum
    0x75, 0x08,   //   Report Size (8)
    0x95, 0x06,   //   Report Count (6)
    0x81, 0x00,   //   Input (Data, Array): keys
    0xC0,         // End Collection
};

bool isModifier(quint8 usage)
{
    return usage >= kFirstModifier && usage <= kLastModifier;
}

} // namespace

QByteArray HidKeyboard::reportDescriptor()
{
    return QByteArray(reinterpret_cast<const char*>(kDescriptor), int(sizeof kDescriptor));
}

bool HidKeyboard::isSupported(quint8 usage)
{
    return isModifier(usage) || (usage >= 0x04 && usage <= kMaxUsage);
}

bool HidKeyboard::set(quint8 usage, bool down)
{
    if (!isSupported(usage))
        return false;
    if (isModifier(usage)) {
        const quint8 bit = quint8(1u << (usage - kFirstModifier));
        const quint8 next = down ? quint8(m_modifiers | bit) : quint8(m_modifiers & ~bit);
        if (next == m_modifiers)
            return false;
        m_modifiers = next;
        return true;
    }
    if (m_keys[usage] == down)
        return false;
    m_keys[usage] = down;
    return true;
}

bool HidKeyboard::releaseAll()
{
    bool any = m_modifiers != 0;
    for (bool key : m_keys)
        any = any || key;
    m_modifiers = 0;
    m_keys.fill(false);
    return any;
}

QByteArray HidKeyboard::report() const
{
    QByteArray r(2 + kReportKeys, '\0');
    r[0] = char(m_modifiers);
    int n = 0;
    for (int usage = 0x04; usage <= kMaxUsage; ++usage) {
        if (!m_keys[size_t(usage)])
            continue;
        if (n == kReportKeys) {   // a 7th key: phantom state
            for (int i = 0; i < kReportKeys; ++i)
                r[2 + i] = kRollOver;
            break;
        }
        r[2 + n++] = char(usage);
    }
    return r;
}

} // namespace sp
