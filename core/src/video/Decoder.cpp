#include "sp/video/Decoder.h"

#include "sp/protocol/Constants.h"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/error.h>
#include <libavutil/frame.h>
#include <libavutil/hwcontext.h>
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

// GPU decoders to try, in order.
constexpr AVHWDeviceType kHwTypes[] = {
#if defined(Q_OS_WIN)
    AV_HWDEVICE_TYPE_D3D11VA, AV_HWDEVICE_TYPE_DXVA2,
#elif defined(Q_OS_MACOS)
    AV_HWDEVICE_TYPE_VIDEOTOOLBOX,
#else
    AV_HWDEVICE_TYPE_VAAPI,
#endif
};

// The codec's GPU pixel format for a device type, AV_PIX_FMT_NONE when it has none.
AVPixelFormat hwPixelFormat(const AVCodec* codec, AVHWDeviceType type)
{
    for (int i = 0;; ++i) {
        const AVCodecHWConfig* config = avcodec_get_hw_config(codec, i);
        if (!config)
            return AV_PIX_FMT_NONE;
        if ((config->methods & AV_CODEC_HW_CONFIG_METHOD_HW_DEVICE_CTX) && config->device_type == type)
            return config->pix_fmt;
    }
}

// Whether an Annex B packet begins with the stream's parameter sets (H.264 SPS, H.265 VPS).
bool beginsWithParameterSets(quint32 codecId, const QByteArray& data)
{
    const qsizetype nal = data.startsWith(QByteArray("\0\0\0\1", 4)) ? 4 : data.startsWith(QByteArray("\0\0\1", 3)) ? 3 : -1;
    if (nal < 0 || nal >= data.size())
        return false;
    const int header = uchar(data.at(nal));
    return codecId == proto::kCodecH265 ? ((header >> 1) & 0x3F) == 32 : (header & 0x1F) == 7;
}

// get_format: the GPU format when the codec offers it for this stream, else its first software
// format (the list is in the codec's order of preference, software ones last).
AVPixelFormat chooseFormat(AVCodecContext* ctx, const AVPixelFormat* formats)
{
    const AVPixelFormat wanted = AVPixelFormat(*static_cast<const int*>(ctx->opaque));
    AVPixelFormat software = AV_PIX_FMT_NONE;
    for (const AVPixelFormat* f = formats; *f != AV_PIX_FMT_NONE; ++f) {
        if (*f == wanted)
            return *f;
        software = *f;
    }
    return software;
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

QString Decoder::hardwareName() const
{
    return m_hwName;
}

quint64 Decoder::hardwareFrames() const
{
    return m_hwFrames;
}

bool Decoder::open(quint32 codecId, QSize initialSize, QString* error, bool hardware)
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
    m_codecId = codecId;
    m_hwFailAfter = qEnvironmentVariableIntValue("SP_DECODER_HW_FAIL_AFTER");
    m_ctx->flags |= AV_CODEC_FLAG_LOW_DELAY;   // as scrcpy (demuxer.c:188)
    m_ctx->thread_count = 1;                   // frame threading adds a frame of delay per thread
    m_ctx->width = initialSize.width();        // initial size only; every frame carries its own
    m_ctx->height = initialSize.height();
    m_ctx->pix_fmt = AV_PIX_FMT_YUV420P;
    if (hardware) {
        for (const AVHWDeviceType type : kHwTypes) {
            const AVPixelFormat format = hwPixelFormat(codec, type);
            AVBufferRef* device = nullptr;
            if (format == AV_PIX_FMT_NONE || av_hwdevice_ctx_create(&device, type, nullptr, nullptr, 0) < 0)
                continue;
            m_ctx->hw_device_ctx = device;   // the context owns the reference
            m_hwFormat = format;
            m_ctx->opaque = &m_hwFormat;
            m_ctx->get_format = chooseFormat;
            m_hwName = QString::fromLatin1(av_hwdevice_get_type_name(type));
            break;
        }
    }
    const int r = avcodec_open2(m_ctx, codec, nullptr);
    if (r < 0 && !m_hwName.isEmpty())
        return open(codecId, initialSize, error, false);   // the GPU decoder would not open: software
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
    if (m_hwFormat != -1 && beginsWithParameterSets(m_codecId, merged.data))
        m_headerPacket = merged.data;
    if (decodePacket(merged, onFrame, error))
        return true;
    if (m_hwFormat != -1 && ++m_hwErrors >= kMaxHwErrors)
        fallBackToSoftware();
    return false;
}

// The pictures so far are lost with the GPU: the software decoder gets the parameter sets (the
// device sends them only once) and starts at the next key frame.
void Decoder::fallBackToSoftware()
{
    proto::Packet headers;
    headers.data = m_headerPacket;
    if (!open(m_codecId, QSize(m_ctx->width, m_ctx->height), nullptr, false))
        return;
    decodePacket(headers, [](const VideoFrame&) {}, nullptr);
    flush();   // keeps the parameter sets
}

bool Decoder::decodePacket(const proto::Packet& merged, const std::function<void(const VideoFrame&)>& onFrame, QString* error)
{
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
            const AVFrame* picture = m_frame;
            if (m_hwFormat != -1 && m_frame->format == m_hwFormat) {   // on the GPU: download it
                if (!m_downloaded)
                    m_downloaded = av_frame_alloc();
                int tr = m_downloaded ? 0 : AVERROR(ENOMEM);
                if (m_hwFailAfter > 0 && m_hwFrames >= quint64(m_hwFailAfter))
                    tr = AVERROR_UNKNOWN;
                if (tr >= 0) {
                    av_frame_unref(m_downloaded);
                    tr = av_hwframe_transfer_data(m_downloaded, m_frame, 0);
                }
                if (tr >= 0)
                    tr = av_frame_copy_props(m_downloaded, m_frame);
                if (tr < 0) {
                    av_frame_unref(m_frame);
                    setError(error, avError("av_hwframe_transfer_data", tr));
                    return false;
                }
                picture = m_downloaded;
                ++m_hwFrames;
            }
            const bool ok = emitFrame(picture, onFrame, error);
            if (ok)
                m_hwErrors = 0;
            av_frame_unref(m_frame);
            if (m_downloaded)
                av_frame_unref(m_downloaded);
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

bool Decoder::emitFrame(const AVFrame* frame, const std::function<void(const VideoFrame&)>& onFrame, QString* error)
{
    // The size can change at any frame after a rotation: always read it from the frame.
    const int width = frame->width, height = frame->height;
    if (frame->format == AV_PIX_FMT_NV12) {
        // What GPU decoders download: Y, then U and V interleaved. Split the chroma by hand
        // (exact, and no swscale context for the common case).
        VideoFrame out = allocateFrame(width, height);
        out.ptsUs = frame->pts == AV_NOPTS_VALUE ? 0 : frame->pts;
        const FrameColor color = frameColor(frame->colorspace, frame->color_range, frame->format, false);
        out.matrix = color.matrix;
        out.fullRange = color.fullRange;
        for (int y = 0; y < height; ++y)
            std::memcpy(out.planes[0].data() + qsizetype(y) * out.strides[0], frame->data[0] + qsizetype(y) * frame->linesize[0],
                        size_t(out.strides[0]));
        const int chromaWidth = out.strides[1], chromaHeight = (height + 1) / 2;
        for (int y = 0; y < chromaHeight; ++y) {
            const uint8_t* uv = frame->data[1] + qsizetype(y) * frame->linesize[1];
            char* u = out.planes[1].data() + qsizetype(y) * out.strides[1];
            char* v = out.planes[2].data() + qsizetype(y) * out.strides[2];
            for (int x = 0; x < chromaWidth; ++x) {
                u[x] = char(uv[2 * x]);
                v[x] = char(uv[2 * x + 1]);
            }
        }
        onFrame(out);
        return true;
    }
    const AVFrame* yuv = frame;
    if (frame->format != AV_PIX_FMT_YUV420P) {
        // swscale may touch bytes past a row end (SIMD), so convert into a padded AVFrame first.
        m_sws = sws_getCachedContext(m_sws, width, height, AVPixelFormat(frame->format), width, height,
                                     AV_PIX_FMT_YUV420P, SWS_BILINEAR, nullptr, nullptr, nullptr);
        if (!m_converted)
            m_converted = av_frame_alloc();
        if (!m_sws || !m_converted) {
            setError(error, QStringLiteral("cannot convert pixel format %1 to yuv420p").arg(frame->format));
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
            sws_scale(m_sws, frame->data, frame->linesize, 0, height, m_converted->data, m_converted->linesize);
        if (scaled != height) {
            av_frame_unref(m_converted);
            setError(error, QStringLiteral("sws_scale to yuv420p wrote %1 of %2 rows").arg(scaled).arg(height));
            return false;
        }
        yuv = m_converted;
    }

    VideoFrame out = allocateFrame(width, height);
    out.ptsUs = frame->pts == AV_NOPTS_VALUE ? 0 : frame->pts;
    const FrameColor color = frameColor(frame->colorspace, frame->color_range, frame->format, yuv == m_converted);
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
    av_frame_free(&m_downloaded);
    m_hwFormat = -1;
    m_hwName.clear();
    m_hwFrames = 0;
    m_hwErrors = 0;
    m_headerPacket.clear();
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
