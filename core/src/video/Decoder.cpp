#include "sp/video/Decoder.h"

#include "sp/protocol/Constants.h"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/error.h>
#include <libavutil/frame.h>
#include <libavutil/pixfmt.h>
#include <libswscale/swscale.h>
}

#include <QStringList>

#include <cstring>

namespace sp {

namespace {

QString avError(const char* what, int code)
{
    char text[AV_ERROR_MAX_STRING_SIZE] = {};
    av_strerror(code, text, sizeof text);
    return QStringLiteral("%1: %2").arg(QLatin1String(what), QString::fromUtf8(text));
}

void setError(QString* error, const QString& text)
{
    if (error)
        *error = text;
}

// Tightly packed YUV420P planes: stride == plane width (RENDER §2.4).
VideoFrame allocateFrame(int width, int height)
{
    VideoFrame f;
    f.width = width;
    f.height = height;
    const int chromaWidth = (width + 1) / 2, chromaHeight = (height + 1) / 2;
    f.strides = {width, chromaWidth, chromaWidth};
    f.planes[0] = QByteArray(qsizetype(width) * height, Qt::Uninitialized);
    f.planes[1] = QByteArray(qsizetype(chromaWidth) * chromaHeight, Qt::Uninitialized);
    f.planes[2] = QByteArray(qsizetype(chromaWidth) * chromaHeight, Qt::Uninitialized);
    return f;
}

AVCodecID decoderId(quint32 codecId)
{
    if (codecId == proto::kCodecH264)
        return AV_CODEC_ID_H264;
    if (codecId == proto::kCodecH265)
        return AV_CODEC_ID_HEVC;
    return AV_CODEC_ID_NONE;
}

bool isYuvjFormat(int fmt)
{
    return fmt == AV_PIX_FMT_YUVJ420P || fmt == AV_PIX_FMT_YUVJ422P || fmt == AV_PIX_FMT_YUVJ444P
        || fmt == AV_PIX_FMT_YUVJ440P || fmt == AV_PIX_FMT_YUVJ411P;
}

} // namespace

Decoder::FrameColor Decoder::frameColor(int avColorspace, int avColorRange, int avPixFmt, bool convertedToYuv420p)
{
    FrameColor c;
    if (avColorspace == AVCOL_SPC_BT470BG || avColorspace == AVCOL_SPC_SMPTE170M)
        c.matrix = VideoFrame::ColorMatrix::Bt601;
    if (isYuvjFormat(avPixFmt))
        c.fullRange = !convertedToYuv420p;   // swscale maps YUVJ (full) to YUV420P (limited)
    else
        c.fullRange = avColorRange == AVCOL_RANGE_JPEG;   // swscale copies the range of other formats as is
    return c;
}

bool Decoder::available(quint32 codecId)
{
    const AVCodecID id = decoderId(codecId);
    return id != AV_CODEC_ID_NONE && avcodec_find_decoder(id) != nullptr;
}

QString Decoder::capabilities()
{
    QStringList parts;
    for (quint32 codec : {proto::kCodecH264, proto::kCodecH265})
        parts << QStringLiteral("%1 %2").arg(proto::codecName(codec), available(codec) ? QStringLiteral("available")
                                                                                       : QStringLiteral("MISSING"));
    return parts.join(QStringLiteral(", "));
}

Decoder::~Decoder()
{
    close();
}

bool Decoder::open(quint32 codecId, QSize initialSize, QString* error)
{
    close();

    const AVCodecID id = decoderId(codecId);
    if (codecId == proto::kCodecAV1) {
        setError(error, QStringLiteral("av1 not supported in v1"));
        return false;
    }
    if (id == AV_CODEC_ID_NONE) {
        setError(error, QStringLiteral("unsupported video codec %1").arg(proto::codecName(codecId)));
        return false;
    }

    const AVCodec* codec = avcodec_find_decoder(id);
    if (!codec) {
        setError(error, QStringLiteral("no FFmpeg decoder for %1").arg(proto::codecName(codecId)));
        return false;
    }
    m_ctx = avcodec_alloc_context3(codec);
    m_packet = av_packet_alloc();
    m_frame = av_frame_alloc();
    if (!m_ctx || !m_packet || !m_frame) {
        close();
        setError(error, QStringLiteral("out of memory"));
        return false;
    }
    m_ctx->flags |= AV_CODEC_FLAG_LOW_DELAY;   // as scrcpy (demuxer.c:188)
    m_ctx->thread_count = 1;                   // frame threading adds a frame of delay per thread
    m_ctx->width = initialSize.width();        // initial size only; every frame carries its own
    m_ctx->height = initialSize.height();
    m_ctx->pix_fmt = AV_PIX_FMT_YUV420P;
    const int r = avcodec_open2(m_ctx, codec, nullptr);
    if (r < 0) {
        close();
        setError(error, avError("avcodec_open2", r));
        return false;
    }
    return true;
}

bool Decoder::decode(const proto::Packet& merged, const std::function<void(const VideoFrame&)>& onFrame, QString* error)
{
    if (!m_ctx) {
        setError(error, QStringLiteral("decoder not open"));
        return false;
    }
    // A config-only packet must never reach libavcodec (scrcpy decoder.c:36-42); the merger
    // prepends it to the next frame instead. An empty packet would put the codec into drain mode.
    if (merged.header.config || merged.data.isEmpty())
        return true;

    int r = av_new_packet(m_packet, int(merged.data.size()));   // av_malloc'ed + zeroed padding
    if (r < 0) {
        setError(error, avError("av_new_packet", r));
        return false;
    }
    std::memcpy(m_packet->data, merged.data.constData(), size_t(merged.data.size()));
    m_packet->pts = merged.header.ptsUs;
    m_packet->dts = m_packet->pts;
    if (merged.header.keyFrame)
        m_packet->flags |= AV_PKT_FLAG_KEY;

    // Emits every frame the decoder has ready; false on a receive or conversion error.
    const auto receiveFrames = [&]() {
        for (;;) {
            const int rr = avcodec_receive_frame(m_ctx, m_frame);
            if (rr == AVERROR(EAGAIN) || rr == AVERROR_EOF)
                return true;
            if (rr < 0) {
                setError(error, avError("avcodec_receive_frame", rr));
                return false;
            }
            const bool ok = emitFrame(onFrame, error);
            av_frame_unref(m_frame);
            if (!ok)
                return false;
        }
    };

    r = avcodec_send_packet(m_ctx, m_packet);
    if (r == AVERROR(EAGAIN)) {
        // Output is full: drain it, then resend the same packet once.
        if (!receiveFrames()) {
            av_packet_unref(m_packet);
            return false;
        }
        r = avcodec_send_packet(m_ctx, m_packet);
        if (r == AVERROR(EAGAIN)) {
            av_packet_unref(m_packet);
            setError(error, QStringLiteral("avcodec_send_packet: decoder still refuses input after draining"));
            return false;
        }
    }
    av_packet_unref(m_packet);
    if (r < 0) {
        setError(error, avError("avcodec_send_packet", r));
        return false;
    }
    return receiveFrames();
}

bool Decoder::emitFrame(const std::function<void(const VideoFrame&)>& onFrame, QString* error)
{
    // The size can change at any frame after a rotation: always read it from the frame.
    const int width = m_frame->width, height = m_frame->height;
    const AVFrame* yuv = m_frame;
    if (m_frame->format != AV_PIX_FMT_YUV420P) {
        // swscale may touch bytes past a row end (SIMD), so convert into a padded AVFrame first.
        m_sws = sws_getCachedContext(m_sws, width, height, AVPixelFormat(m_frame->format), width, height,
                                     AV_PIX_FMT_YUV420P, SWS_BILINEAR, nullptr, nullptr, nullptr);
        if (!m_converted)
            m_converted = av_frame_alloc();
        if (!m_sws || !m_converted) {
            setError(error, QStringLiteral("cannot convert pixel format %1 to yuv420p").arg(m_frame->format));
            return false;
        }
        av_frame_unref(m_converted);
        m_converted->format = AV_PIX_FMT_YUV420P;
        m_converted->width = width;
        m_converted->height = height;
        const int r = av_frame_get_buffer(m_converted, 0);
        if (r < 0) {
            setError(error, avError("av_frame_get_buffer", r));
            return false;
        }
        const int scaled =
            sws_scale(m_sws, m_frame->data, m_frame->linesize, 0, height, m_converted->data, m_converted->linesize);
        if (scaled != height) {
            av_frame_unref(m_converted);
            setError(error, QStringLiteral("sws_scale to yuv420p wrote %1 of %2 rows").arg(scaled).arg(height));
            return false;
        }
        yuv = m_converted;
    }

    VideoFrame out = allocateFrame(width, height);
    out.ptsUs = m_frame->pts == AV_NOPTS_VALUE ? 0 : m_frame->pts;
    const FrameColor color = frameColor(m_frame->colorspace, m_frame->color_range, m_frame->format, yuv == m_converted);
    out.matrix = color.matrix;
    out.fullRange = color.fullRange;
    const int rows[3] = {height, (height + 1) / 2, (height + 1) / 2};
    for (int i = 0; i < 3; ++i) {
        char* dst = out.planes[i].data();
        for (int y = 0; y < rows[i]; ++y)
            std::memcpy(dst + qsizetype(y) * out.strides[i], yuv->data[i] + qsizetype(y) * yuv->linesize[i],
                        size_t(out.strides[i]));
    }
    if (yuv == m_converted)
        av_frame_unref(m_converted);
    onFrame(out);
    return true;
}

void Decoder::flush()
{
    if (m_ctx)
        avcodec_flush_buffers(m_ctx);
}

void Decoder::close()
{
    avcodec_free_context(&m_ctx);
    av_packet_free(&m_packet);
    av_frame_free(&m_frame);
    av_frame_free(&m_converted);
    sws_freeContext(m_sws);
    m_sws = nullptr;
}

QImage Decoder::toImage(const VideoFrame& frame)
{
    if (!frame.isValid())
        return {};
    const int width = frame.width, height = frame.height;
    const int rows[3] = {height, (height + 1) / 2, (height + 1) / 2};
    const int rowBytes[3] = {width, (width + 1) / 2, (width + 1) / 2};
    for (int i = 0; i < 3; ++i) {
        if (frame.strides[i] < rowBytes[i] || frame.planes[i].size() < qsizetype(frame.strides[i]) * rows[i])
            return {};   // malformed frame
    }
    QImage image(width, height, QImage::Format_RGB32);
    if (image.isNull())
        return {};

    // swscale may touch bytes past a row end (SIMD): go through padded AVFrames on both sides.
    AVFrame* src = av_frame_alloc();
    AVFrame* dst = av_frame_alloc();
    // Format_RGB32 is 0xffRRGGBB as a native uint32, i.e. bytes B,G,R,A on little-endian.
    const AVPixelFormat rgb = Q_BYTE_ORDER == Q_LITTLE_ENDIAN ? AV_PIX_FMT_BGRA : AV_PIX_FMT_ARGB;
    SwsContext* sws = sws_getContext(width, height, AV_PIX_FMT_YUV420P, width, height, rgb, SWS_BILINEAR,
                                     nullptr, nullptr, nullptr);
    bool ok = src && dst && sws;
    if (ok) {
        // The frame's own matrix and range (swscale's default is BT.601 limited), full-range RGB out.
        const int* matrix = sws_getCoefficients(frame.matrix == VideoFrame::ColorMatrix::Bt601 ? SWS_CS_ITU601 : SWS_CS_ITU709);
        sws_setColorspaceDetails(sws, matrix, frame.fullRange ? 1 : 0, sws_getCoefficients(SWS_CS_DEFAULT), 1, 0, 1 << 16,
                                 1 << 16);
        src->format = AV_PIX_FMT_YUV420P;
        src->width = width;
        src->height = height;
        dst->format = rgb;
        dst->width = width;
        dst->height = height;
        ok = av_frame_get_buffer(src, 0) >= 0 && av_frame_get_buffer(dst, 0) >= 0;
    }
    if (ok) {
        for (int i = 0; i < 3; ++i) {
            const char* plane = frame.planes[i].constData();
            for (int y = 0; y < rows[i]; ++y)
                std::memcpy(src->data[i] + qsizetype(y) * src->linesize[i], plane + qsizetype(y) * frame.strides[i],
                            size_t(rowBytes[i]));
        }
        ok = sws_scale(sws, src->data, src->linesize, 0, height, dst->data, dst->linesize) == height;
    }
    if (ok) {
        for (int y = 0; y < height; ++y)
            std::memcpy(image.scanLine(y), dst->data[0] + qsizetype(y) * dst->linesize[0], size_t(width) * 4);
    }
    sws_freeContext(sws);
    av_frame_free(&src);
    av_frame_free(&dst);
    return ok ? image : QImage();
}

} // namespace sp
