#include "sp/protocol/ControlMessage.h"

#include <algorithm>
#include <cmath>

namespace sp::proto {

namespace {

void putU8(QByteArray& b, quint8 v) { b.append(char(v)); }

void putU16(QByteArray& b, quint16 v)
{
    putU8(b, quint8(v >> 8));
    putU8(b, quint8(v));
}

void putU32(QByteArray& b, quint32 v)
{
    putU16(b, quint16(v >> 16));
    putU16(b, quint16(v));
}

void putU64(QByteArray& b, quint64 v)
{
    putU32(b, quint32(v >> 32));
    putU32(b, quint32(v));
}

QByteArray header(ControlType t)
{
    QByteArray b;
    putU8(b, quint8(t));
    return b;
}

// Length of `utf8` cut to at most `maxLen` bytes without splitting a code point (control_msg.c:75-84).
qsizetype utf8TruncatedLength(const QByteArray& utf8, qsizetype maxLen)
{
    if (utf8.size() <= maxLen)
        return utf8.size();
    qsizetype len = maxLen;
    while (len > 0 && (quint8(utf8[len]) & 0xC0) == 0x80)
        --len;
    return len;
}

QByteArray truncatedUtf8(const QString& text, qsizetype maxLen)
{
    const QByteArray utf8 = text.toUtf8();
    return utf8.left(utf8TruncatedLength(utf8, maxLen));
}

} // namespace

QByteArray injectKeycode(KeyAction a, qint32 keycode, quint32 repeat, qint32 metaState)
{
    QByteArray b = header(ControlType::InjectKeycode);
    putU8(b, quint8(a));
    putU32(b, quint32(keycode));
    putU32(b, repeat);
    putU32(b, quint32(metaState));
    return b;
}

QByteArray injectText(const QString& utf8Text)
{
    const QByteArray text = truncatedUtf8(utf8Text, kInjectTextMaxLen);
    QByteArray b = header(ControlType::InjectText);
    putU32(b, quint32(text.size()));
    b.append(text);
    return b;
}

QByteArray injectTouch(MotionAction a, quint64 pointerId, QPoint pos, QSize screen, float pressure, qint32 actionButton,
                       qint32 buttons)
{
    QByteArray b = header(ControlType::InjectTouch);
    putU8(b, quint8(a));
    putU64(b, pointerId);
    putU32(b, quint32(pos.x()));
    putU32(b, quint32(pos.y()));
    putU16(b, quint16(screen.width()));
    putU16(b, quint16(screen.height()));
    putU16(b, toFixedU16(pressure));
    putU32(b, quint32(actionButton));
    putU32(b, quint32(buttons));
    return b;
}

QByteArray injectScroll(QPoint pos, QSize screen, float hscroll, float vscroll, qint32 buttons)
{
    QByteArray b = header(ControlType::InjectScroll);
    putU32(b, quint32(pos.x()));
    putU32(b, quint32(pos.y()));
    putU16(b, quint16(screen.width()));
    putU16(b, quint16(screen.height()));
    putU16(b, quint16(toFixedI16(hscroll)));
    putU16(b, quint16(toFixedI16(vscroll)));
    putU32(b, quint32(buttons));
    return b;
}

QByteArray backOrScreenOn(KeyAction a)
{
    QByteArray b = header(ControlType::BackOrScreenOn);
    putU8(b, quint8(a));
    return b;
}

QByteArray expandNotificationPanel() { return header(ControlType::ExpandNotificationPanel); }
QByteArray expandSettingsPanel() { return header(ControlType::ExpandSettingsPanel); }
QByteArray collapsePanels() { return header(ControlType::CollapsePanels); }

QByteArray getClipboard(CopyKey k)
{
    QByteArray b = header(ControlType::GetClipboard);
    putU8(b, quint8(k));
    return b;
}

QByteArray setClipboard(quint64 sequence, bool paste, const QString& text)
{
    const QByteArray utf8 = truncatedUtf8(text, kClipboardTextMaxLen);
    QByteArray b = header(ControlType::SetClipboard);
    putU64(b, sequence);
    putU8(b, quint8(paste));
    putU32(b, quint32(utf8.size()));
    b.append(utf8);
    return b;
}

QByteArray setDisplayPower(bool on)
{
    QByteArray b = header(ControlType::SetDisplayPower);
    putU8(b, quint8(on));
    return b;
}

QByteArray rotateDevice() { return header(ControlType::RotateDevice); }
QByteArray openHardKeyboardSettings() { return header(ControlType::OpenHardKeyboardSettings); }
QByteArray resetVideo() { return header(ControlType::ResetVideo); }

QByteArray startApp(const QString& name)
{
    const QByteArray utf8 = truncatedUtf8(name, 255);
    QByteArray b = header(ControlType::StartApp);
    putU8(b, quint8(utf8.size()));
    b.append(utf8);
    return b;
}

QByteArray uhidCreate(quint16 id, quint16 vendorId, quint16 productId, const QByteArray& name, const QByteArray& reportDesc)
{
    const QByteArray n = name.left(utf8TruncatedLength(name, 127));
    const QByteArray desc = reportDesc.left(0xFFFF);
    QByteArray b = header(ControlType::UhidCreate);
    putU16(b, id);
    putU16(b, vendorId);
    putU16(b, productId);
    putU8(b, quint8(n.size()));
    b.append(n);
    putU16(b, quint16(desc.size()));
    b.append(desc);
    return b;
}

QByteArray uhidInput(quint16 id, const QByteArray& data)
{
    const QByteArray d = data.left(0xFFFF);
    QByteArray b = header(ControlType::UhidInput);
    putU16(b, id);
    putU16(b, quint16(d.size()));
    b.append(d);
    return b;
}

QByteArray uhidDestroy(quint16 id)
{
    QByteArray b = header(ControlType::UhidDestroy);
    putU16(b, id);
    return b;
}

quint16 toFixedU16(float f)
{
    if (std::isnan(f))
        return 0;
    const quint32 u = quint32(std::clamp(f, 0.0f, 1.0f) * 65536.0f);
    return quint16(std::min<quint32>(u, 0xFFFF));
}

qint16 toFixedI16(float f)
{
    if (std::isnan(f))
        return 0;
    const qint32 i = qint32(std::clamp(f, -1.0f, 1.0f) * 32768.0f);
    return qint16(std::min<qint32>(i, 0x7FFF));
}

} // namespace sp::proto
