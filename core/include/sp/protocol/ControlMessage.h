#pragma once

// Control message encoders (client -> server), byte layouts PROTO §E.1–E.18.
// Each function returns one complete message (type byte + body), ready for a single socket write.
// Strings are UTF-8 and truncated on a code-point boundary to the protocol limit.

#include "sp/protocol/Constants.h"

#include <QByteArray>
#include <QPoint>
#include <QSize>
#include <QString>

namespace sp::proto {

QByteArray injectKeycode(KeyAction a, qint32 keycode, quint32 repeat, qint32 metaState);          // 14 bytes
QByteArray injectText(const QString& utf8Text);        // truncates to 300 bytes on a UTF-8 boundary
// pos in video-frame pixels; screen = size of the most recently decoded frame (server drops on mismatch).
QByteArray injectTouch(MotionAction a, quint64 pointerId, QPoint pos, QSize screen, float pressure, qint32 actionButton, qint32 buttons); // 32 bytes
// hscroll/vscroll are already divided by 16 (one wheel notch = 1/16), clamped to [-1, 1].
QByteArray injectScroll(QPoint pos, QSize screen, float hscroll, float vscroll, qint32 buttons);     // 21 bytes
QByteArray backOrScreenOn(KeyAction a);               // 2 bytes
QByteArray expandNotificationPanel(); QByteArray expandSettingsPanel(); QByteArray collapsePanels();
QByteArray getClipboard(CopyKey k);                   // 2 bytes
QByteArray setClipboard(quint64 sequence, bool paste, const QString& text);                        // 14+len, truncates to kClipboardTextMaxLen
QByteArray setDisplayPower(bool on);                  // 2 bytes
QByteArray rotateDevice(); QByteArray openHardKeyboardSettings(); QByteArray resetVideo();
QByteArray startApp(const QString& name);             // 2+len, name ≤ 255 bytes
// name ≤ 127 bytes, reportDesc ≤ 65535 bytes (longer input is truncated).
QByteArray uhidCreate(quint16 id, quint16 vendorId, quint16 productId, const QByteArray& name, const QByteArray& reportDesc);
// data ≤ 65535 bytes (longer input is truncated).
QByteArray uhidInput(quint16 id, const QByteArray& data); QByteArray uhidDestroy(quint16 id);

quint16 toFixedU16(float f);   // f*65536 clamped to 0xFFFF (f=1.0 → 0xFFFF)   PROTO §E.3
qint16  toFixedI16(float f);   // clamp f to [-1,1], *32768, cap 0x7FFF        PROTO §E.4 (caller pre-divides by 16)

} // namespace sp::proto
