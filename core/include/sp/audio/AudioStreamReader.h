#pragma once

#include "sp/net/Socket.h"
#include "sp/protocol/FrameHeader.h"

#include <QByteArray>
#include <QObject>
#include <QString>

#include <atomic>

namespace sp {

// The A thread: reads the scrcpy audio socket (PROTO §I).
// The stream is the 4-byte codec id followed by 12-byte-header packets. Whatever the codec, pcm()
// carries 48000 Hz, stereo, signed 16-bit little endian: raw audio as it arrives, Opus through an
// AudioDecoder on this thread.
//
// Same threading contract as VideoStreamReader: created on the GUI thread, moved to its thread,
// run() blocks until EOF, an error or stop(), and always ends with exactly one finished().
class AudioStreamReader : public QObject
{
    Q_OBJECT

public:
    static constexpr int kSampleRate = 48000;
    static constexpr int kChannels = 2;
    static constexpr int kBytesPerFrame = kChannels * 2;
    static constexpr int kMaxDecodeFailures = 50;   // one second of Opus
    static constexpr quint32 kMaxPacketSize = 1u << 20;   // 1 MiB of PCM is over 5 s: a protocol error

    explicit AudioStreamReader(net::Socket audio, QObject* parent = nullptr);
    ~AudioStreamReader() override;

public slots:
    // finished(error, reason): codec id 0 -> (false, "the device cannot capture audio (it needs
    // Android 11 or newer)"), 1 -> (true, "the device could not start audio capture"), any codec
    // but raw and opus -> (true, "unexpected audio codec <name>"), bad packet size or 50 packets
    // in a row that do not decode -> (true, ...), short read after stop() -> (false, "stopped"),
    // any other short read -> (true, "connection closed").
    void run();
    void stop();   // thread-safe, call directly: wakes the blocked read

signals:
    void started();                     // the codec is one we play: pcm() follows
    // For a recorder, from this thread (connect directly): streamInfo() once, before the first
    // packet(), with the codec and its config packet (Opus: OpusHead; raw: empty); then every
    // sound packet as received.
    void streamInfo(quint32 codecId, const QByteArray& extradata);
    void packet(const sp::proto::Packet& raw);
    void pcm(const QByteArray& data);   // whole frames (a multiple of kBytesPerFrame)
    void finished(bool error, const QString& reason);

private:
    void finishShortRead();

    net::Socket m_socket;
    std::atomic<bool> m_stopRequested{false};
};

} // namespace sp
