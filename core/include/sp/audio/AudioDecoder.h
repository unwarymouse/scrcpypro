#pragma once

#include <QByteArray>
#include <QString>
#include <QtGlobal>

struct AVCodecContext;
struct AVFrame;
struct AVPacket;

namespace sp {

// FFmpeg decoder for the device's compressed audio (Opus), producing what raw audio already is:
// signed 16-bit little endian, interleaved stereo, 48 kHz. Not thread-safe: the audio thread only.
class AudioDecoder {
public:
    AudioDecoder() = default;
    ~AudioDecoder();
    AudioDecoder(const AudioDecoder&) = delete;
    AudioDecoder& operator=(const AudioDecoder&) = delete;

    // Whether this build can decode the codec (proto::kCodecOpus with an FFmpeg Opus decoder).
    static bool available(quint32 codecId);

    // `extradata`: the stream's config packet (Opus: the 19-byte OpusHead); may be empty.
    bool open(quint32 codecId, const QByteArray& extradata, QString* error);
    // Appends the packet's sound to *pcm. false + text on a decode error (the next packet may work).
    bool decode(const QByteArray& packet, QByteArray* pcm, QString* error);
    void close();

    // How long an Opus packet plays, from its first bytes (RFC 6716 §3.1); 0 for a malformed one.
    static qint64 opusPacketDurationUs(const QByteArray& packet);

private:
    AVCodecContext* m_ctx = nullptr;
    AVPacket* m_packet = nullptr;
    AVFrame* m_frame = nullptr;
};

} // namespace sp
