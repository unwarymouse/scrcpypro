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
    static constexpr int kMaxHwErrors = 3;   // failed packets without a GPU frame between them

    Decoder() = default;
    ~Decoder();
    Decoder(const Decoder&) = delete;
    Decoder& operator=(const Decoder&) = delete;

    // h264/h265 only; AV1 -> error "av1 not supported in v1". Reopening closes the previous codec.
    // `hardware`: decode on the GPU when this machine can (D3D11VA, then DXVA2, on Windows; VAAPI
    // on Linux; VideoToolbox on macOS) and copy each picture back to memory; otherwise, or when the
    // stream turns out not to be supported there, decoding is in software as without it. A GPU that
    // fails later (a driver reset loses the device for good) is given up after kMaxHwErrors packets.
    bool open(quint32 codecId, QSize initialSize, QString* error, bool hardware = false);
    QString hardwareName() const;       // "d3d11va", ... when open() set up a GPU decoder, else empty
    quint64 hardwareFrames() const;     // frames that really came from the GPU since open()

    // `merged` must already have the config prepended (PacketMerger). Calls onFrame 0..n times.
    // Returns false with the av_strerror text on a decode error (the session decides what to do).
    bool decode(const proto::Packet& merged, const std::function<void(const VideoFrame&)>& onFrame, QString* error);

    void flush();   // avcodec_flush_buffers
    void close();

    static QImage toImage(const VideoFrame& frame);   // swscale YUV420P -> RGB32 (screenshots)

    // The colour description of a decoded frame (FFmpeg enum values as ints). `convertedToYuv420p`:
    // the frame went through swscale, which turns a YUVJ format into limited-range YUV420P.
    struct FrameColor {
        VideoFrame::ColorMatrix matrix = VideoFrame::ColorMatrix::Bt709;
        bool fullRange = false;
    };
    static FrameColor frameColor(int avColorspace, int avColorRange, int avPixFmt, bool convertedToYuv420p);

    // Whether in-app tabs can decode this codec here: h264/h265 with an FFmpeg decoder (av1: never).
    static bool available(quint32 codecId);
    static QString capabilities();   // "h264 available, h265 available" ("MISSING" for an absent one)

private:
    bool decodePacket(const proto::Packet& merged, const std::function<void(const VideoFrame&)>& onFrame, QString* error);
    void fallBackToSoftware();
    bool emitFrame(const AVFrame* frame, const std::function<void(const VideoFrame&)>& onFrame, QString* error);

    AVCodecContext* m_ctx = nullptr;
    AVPacket* m_packet = nullptr;
    AVFrame* m_frame = nullptr;
    // Conversion state, used only when the decoder outputs something other than YUV420P.
    AVFrame* m_converted = nullptr;
    SwsContext* m_sws = nullptr;
    // Hardware decoding: the GPU pixel format the codec was told to use (-1 = software) and the
    // frame each GPU picture is downloaded into.
    int m_hwFormat = -1;
    AVFrame* m_downloaded = nullptr;
    QString m_hwName;
    quint64 m_hwFrames = 0;
    int m_hwErrors = 0;         // packets that failed on the GPU decoder since it last gave a frame
    int m_hwFailAfter = 0;      // test hook: SP_DECODER_HW_FAIL_AFTER=n, downloads fail after n frames
    quint32 m_codecId = 0;
    QByteArray m_headerPacket;  // GPU decoding: the last packet with parameter sets, for a software decoder
};

} // namespace sp
