#pragma once

#include "sp/net/Socket.h"
#include "sp/protocol/FrameHeader.h"

#include <QMetaType>
#include <QObject>
#include <QString>

#include <atomic>

namespace sp {

// The R thread: turns the scrcpy video socket into decodable packets (PROTO §C.2, §D).
//
// The owner creates it on the GUI thread with a socket already past the dummy byte and the
// 64-byte device name (the next bytes are the 12-byte codec meta), calls moveToThread(R),
// connects R's started() to run() and finished() to R's quit(). run() blocks in socket reads
// until EOF, an error or stop(); it always ends with exactly one finished().
//
// H.264/H.265 config packets (SPS/PPS) go through PacketMerger: packet() carries only decodable
// packets with the pending config prepended; rawPacket() carries every packet as received (for
// the recorder), emitted before the merge. AV1 packets are not merged: every one goes to both.
class VideoStreamReader : public QObject
{
    Q_OBJECT

public:
    static constexpr quint32 kMaxPacketSize = 16u << 20;  // 16 MiB; larger (or empty) = protocol error

    explicit VideoStreamReader(net::Socket video, QObject* parent = nullptr);
    ~VideoStreamReader() override;

    // Bytes consumed from the socket so far (codec meta + headers + payloads); any thread.
    quint64 bytesReceived() const;

public slots:
    // finished(error, reason): codec id 0 → (true, "video disabled by device"), 1 → (true,
    // "device configuration error"), not a video codec → (true, "unsupported codec <name>"),
    // empty or > 16 MiB packet → (true, "invalid packet size <n>"), short read after stop() →
    // (false, "stopped"), any other short read → (true, "connection closed").
    void run();
    // Thread-safe; call it DIRECTLY (not queued: R is blocked in run()). Wakes the blocked read.
    void stop();

signals:
    void codecMeta(sp::proto::CodecMeta meta);
    void packet(sp::proto::Packet merged);   // ready for Decoder::decode
    void rawPacket(sp::proto::Packet raw);   // every packet, config included
    void finished(bool error, const QString& reason);

private:
    bool readExact(void* buf, int len);
    void finishShortRead();

    net::Socket m_socket;
    proto::PacketMerger m_merger;
    std::atomic<bool> m_stopRequested{false};
    std::atomic<quint64> m_bytesReceived{0};
};

} // namespace sp

Q_DECLARE_METATYPE(sp::proto::CodecMeta)
Q_DECLARE_METATYPE(sp::proto::Packet)
