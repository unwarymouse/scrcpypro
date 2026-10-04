#pragma once

#include "sp/VideoFrame.h"
#include "sp/protocol/FrameHeader.h"

#include <QImage>
#include <QSize>
#include <QString>

#include <functional>

struct AVCodecContext;
struct AVFrame;
struct AVPacket;
struct SwsContext;

namespace sp {

// FFmpeg H.264/H.265 decoder producing tightly packed YUV420P VideoFrames (RENDER §2.2-2.4).
// Not thread-safe: owned and used by the decode thread only.
class Decoder {
public:
    Decoder() = default;
    ~Decoder();
    Decoder(const Decoder&) = delete;
    Decoder& operator=(const Decoder&) = delete;

    // h264/h265 only; AV1 -> error "av1 not supported in v1". Reopening closes the previous codec.
    bool open(quint32 codecId, QSize initialSize, QString* error);

    // `merged` must already have the config prepended (PacketMerger). Calls onFrame 0..n times.
    // Returns false with the av_strerror text on a decode error (the session decides what to do).
    bool decode(const proto::Packet& merged, const std::function<void(const VideoFrame&)>& onFrame, QString* error);

    void flush();   // avcodec_flush_buffers
    void close();

    static QImage toImage(const VideoFrame& frame);   // swscale YUV420P -> RGB32 (screenshots)

private:
    bool emitFrame(const std::function<void(const VideoFrame&)>& onFrame, QString* error);

    AVCodecContext* m_ctx = nullptr;
    AVPacket* m_packet = nullptr;
    AVFrame* m_frame = nullptr;
    // Conversion state, used only when the decoder outputs something other than YUV420P.
    AVFrame* m_converted = nullptr;
    SwsContext* m_sws = nullptr;
};

} // namespace sp
