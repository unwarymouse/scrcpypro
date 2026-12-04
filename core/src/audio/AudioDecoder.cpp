#include "sp/audio/AudioDecoder.h"

#include "sp/protocol/Constants.h"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/channel_layout.h>
#include <libavutil/error.h>
#include <libavutil/frame.h>
#include <libavutil/mem.h>
#include <libavutil/samplefmt.h>
}

#include <algorithm>
#include <array>
#include <cmath>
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

qint16 toS16(float v)
{
    return qint16(std::lrintf(std::clamp(v, -1.0f, 1.0f) * 32767.0f));
}

// One sample of a decoded frame as s16, whatever format the decoder chose.
qint16 sampleAt(const AVFrame* f, int channel, int index, int channels)
{
    switch (AVSampleFormat(f->format)) {
    case AV_SAMPLE_FMT_FLTP:
        return toS16(reinterpret_cast<const float*>(f->extended_data[channel])[index]);
    case AV_SAMPLE_FMT_FLT:
        return toS16(reinterpret_cast<const float*>(f->extended_data[0])[index * channels + channel]);
    case AV_SAMPLE_FMT_S16P:
        return reinterpret_cast<const qint16*>(f->extended_data[channel])[index];
    case AV_SAMPLE_FMT_S16:
        return reinterpret_cast<const qint16*>(f->extended_data[0])[index * channels + channel];
    default:
        return 0;
    }
}

bool supportedFormat(int format)
{
    return format == AV_SAMPLE_FMT_FLTP || format == AV_SAMPLE_FMT_FLT || format == AV_SAMPLE_FMT_S16P
        || format == AV_SAMPLE_FMT_S16;
}

} // namespace

AudioDecoder::~AudioDecoder()
{
    close();
}

bool AudioDecoder::available(quint32 codecId)
{
    return codecId == proto::kCodecOpus && avcodec_find_decoder(AV_CODEC_ID_OPUS) != nullptr;
}

bool AudioDecoder::open(quint32 codecId, const QByteArray& extradata, QString* error)
{
    close();
    const AVCodec* codec = codecId == proto::kCodecOpus ? avcodec_find_decoder(AV_CODEC_ID_OPUS) : nullptr;
    if (!codec) {
        setError(error, QStringLiteral("no FFmpeg decoder for %1 audio").arg(proto::codecName(codecId)));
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
    m_ctx->sample_rate = 48000;
    av_channel_layout_default(&m_ctx->ch_layout, 2);
    m_ctx->request_sample_fmt = AV_SAMPLE_FMT_S16;
    if (!extradata.isEmpty()) {
        m_ctx->extradata = static_cast<uint8_t*>(av_mallocz(size_t(extradata.size()) + AV_INPUT_BUFFER_PADDING_SIZE));
        if (!m_ctx->extradata) {
            close();
            setError(error, QStringLiteral("out of memory"));
            return false;
        }
        std::memcpy(m_ctx->extradata, extradata.constData(), size_t(extradata.size()));
        m_ctx->extradata_size = int(extradata.size());
    }
    const int r = avcodec_open2(m_ctx, codec, nullptr);
    if (r < 0) {
        close();
        setError(error, avError("avcodec_open2", r));
        return false;
    }
    return true;
}

bool AudioDecoder::decode(const QByteArray& packet, QByteArray* pcm, QString* error)
{
    if (!m_ctx) {
        setError(error, QStringLiteral("audio decoder not open"));
        return false;
    }
    if (packet.isEmpty())
        return true;   // an empty packet would put the codec into drain mode
    int r = av_new_packet(m_packet, int(packet.size()));
    if (r < 0) {
        setError(error, avError("av_new_packet", r));
        return false;
    }
    std::memcpy(m_packet->data, packet.constData(), size_t(packet.size()));
    r = avcodec_send_packet(m_ctx, m_packet);
    av_packet_unref(m_packet);
    if (r < 0 && r != AVERROR(EAGAIN)) {
        setError(error, avError("avcodec_send_packet", r));
        return false;
    }
    for (;;) {
        r = avcodec_receive_frame(m_ctx, m_frame);
        if (r == AVERROR(EAGAIN) || r == AVERROR_EOF)
            return true;
        if (r < 0) {
            setError(error, avError("avcodec_receive_frame", r));
            return false;
        }
        const int channels = m_frame->ch_layout.nb_channels;
        if (channels < 1 || !supportedFormat(m_frame->format)) {
            av_frame_unref(m_frame);
            setError(error, QStringLiteral("unsupported decoded audio (format %1, %2 channels)").arg(m_frame->format).arg(channels));
            return false;
        }
        const int right = channels > 1 ? 1 : 0;   // mono plays on both sides
        const qsizetype at = pcm->size();
        pcm->resize(at + qsizetype(m_frame->nb_samples) * 4);
        auto* out = reinterpret_cast<qint16*>(pcm->data() + at);
        for (int i = 0; i < m_frame->nb_samples; ++i) {
            *out++ = sampleAt(m_frame, 0, i, channels);
            *out++ = sampleAt(m_frame, right, i, channels);
        }
        av_frame_unref(m_frame);
    }
}

void AudioDecoder::close()
{
    avcodec_free_context(&m_ctx);   // frees the extradata
    av_packet_free(&m_packet);
    av_frame_free(&m_frame);
}

qint64 AudioDecoder::opusPacketDurationUs(const QByteArray& packet)
{
    if (packet.isEmpty())
        return 0;
    const int toc = uchar(packet.at(0));
    const int config = toc >> 3;
    qint64 frameUs;
    if (config < 12)
        frameUs = std::array<qint64, 4>{10000, 20000, 40000, 60000}[size_t(config & 3)];
    else if (config < 16)
        frameUs = config & 1 ? 20000 : 10000;
    else
        frameUs = std::array<qint64, 4>{2500, 5000, 10000, 20000}[size_t(config & 3)];
    int frames = 1;
    switch (toc & 3) {
    case 0: frames = 1; break;
    case 1:
    case 2: frames = 2; break;
    default:
        if (packet.size() < 2)
            return 0;
        frames = uchar(packet.at(1)) & 0x3F;
    }
    const qint64 total = frameUs * frames;
    return total > 120000 ? 0 : total;   // a packet holds at most 120 ms
}

} // namespace sp
