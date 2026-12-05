#pragma once

// Device -> client messages on the control socket, PROTO §F.

#include "sp/protocol/Constants.h"

#include <QByteArray>
#include <QString>

#include <optional>

namespace sp::proto {

struct DeviceMessage { DeviceMsgType type; QString text; quint64 sequence = 0; quint16 id = 0; QByteArray data; };

// Incremental parser: append() whatever the socket delivered, then drain next() until nullopt.
// Unconsumed bytes are capped at 256 KiB (the stock client's buffer); exceeding it, a declared length
// that could never fit it, or an unknown type byte fails the parser permanently — the stream cannot
// be resynchronised.
class DeviceMessageParser {
public:
    static constexpr qsizetype kMaxBuffered = 1 << 18;

    void append(const QByteArray& bytes);          // accumulate (max 256 KiB; beyond → failed)
    std::optional<DeviceMessage> next();           // one complete message or nullopt (need more bytes)
    bool failed() const;                           // unknown type / oversized → unrecoverable
    // Unconsumed bytes. A reader must append at most kMaxBuffered - buffered() at a time (as the stock
    // client reads into its fixed buffer): a valid stream then never trips the cap.
    qsizetype buffered() const;

private:
    QByteArray m_buffer;
    bool m_failed = false;
};

} // namespace sp::proto
