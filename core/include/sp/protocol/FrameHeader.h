#pragma once

// Video/audio socket framing, PROTO §C.2 and §D.

#include "sp/protocol/Constants.h"

#include <QByteArray>
#include <QMetaType>

namespace sp::proto {

// 12-byte video codec meta sent once after the device name: codec id, initial width, height.
struct CodecMeta { quint32 codecId = 0; quint32 width = 0, height = 0; static CodecMeta parse(const uchar* p12); };

// 12-byte packet header: u64 pts_and_flags (bit 63 config, bit 62 key frame, bits 61..0 pts µs) + u32 size.
struct FrameHeader { bool config = false; bool keyFrame = false; qint64 ptsUs = 0; quint32 size = 0;
    static FrameHeader parse(const uchar* p12); QByteArray serialize() const; /* inverse, for the fake server + tests */ };

struct Packet { FrameHeader header; QByteArray data; };

// Mirrors scrcpy app/src/packet_merger.c — use for H.264/H.265 only. A config packet (SPS/PPS)
// is held back and prepended to the next non-config packet so the decoder sees both at once.
class PacketMerger {
public:
    bool merge(Packet& p);   // config → stored, returns false (do not decode); else prepend stored config (if any), clear it, return true
    bool hasPendingConfig() const;

private:
    QByteArray m_config;   // empty = none pending (the server never sends an empty packet)
};

} // namespace sp::proto

// Queued signals carry these (VideoStreamReader registers them with qRegisterMetaType).
Q_DECLARE_METATYPE(sp::proto::CodecMeta)
Q_DECLARE_METATYPE(sp::proto::Packet)
