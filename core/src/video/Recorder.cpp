#include "sp/video/Recorder.h"

#include "sp/Version.h"
#include "sp/audio/AudioDecoder.h"
#include "sp/protocol/Constants.h"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
#include <libavutil/dict.h>
#include <libavutil/error.h>
#include <libavutil/mem.h>
}

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>

#include <cstring>
#include <utility>

namespace sp {

namespace {

constexpr AVRational kMicroseconds = {1, 1000000};   // scrcpy's SCRCPY_TIME_BASE

QString avError(const QString& what, int code)
{
    char text[AV_ERROR_MAX_STRING_SIZE] = {};
    av_strerror(code, text, sizeof text);
    return QStringLiteral("%1: %2").arg(what, QString::fromUtf8(text));
}

void setError(QString* error, const QString& text)
{
    if (error)
        *error = text;
}

} // namespace

Recorder::~Recorder()
{
    close(nullptr);
}

bool Recorder::open(const QString& path, quint32 codecId, QSize initialSize, Container c, QString* error,
                    bool expectAudio)
{
    close(nullptr);
    m_path = path;
    m_merger = proto::PacketMerger();
    m_extradata.clear();
    m_headerWritten = false;
    m_ptsOrigin = 0;
    m_lastPts = AV_NOPTS_VALUE;
    m_bytes = 0;
    m_packets = 0;
    m_dropped = 0;
    m_lastAudioPts = AV_NOPTS_VALUE;
    m_container = c;
    m_expectAudio = expectAudio;
    m_audioKnown = !expectAudio;
    m_audioStream = -1;
    m_audioCodec = 0;
    m_audioNote.clear();
    m_pending.clear();
    m_pendingBytes = 0;
    m_audioPackets = 0;

    AVCodecID id = AV_CODEC_ID_NONE;
    if (codecId == proto::kCodecH264) {
        id = AV_CODEC_ID_H264;
    } else if (codecId == proto::kCodecH265) {
        id = AV_CODEC_ID_HEVC;
    } else {
        setError(error, QStringLiteral("%1 recording is not supported").arg(proto::codecName(codecId)));
        return false;
    }

    const QString native = QDir::toNativeSeparators(path);
    const char* format = c == Container::Mp4 ? "mp4" : "matroska";
    const QByteArray url = QByteArrayLiteral("file:") + path.toUtf8();   // no protocol guessing from the name
    int r = avformat_alloc_output_context2(&m_ctx, nullptr, format, url.constData());
    if (r < 0 || !m_ctx) {
        m_ctx = nullptr;
        setError(error, avError(QStringLiteral("no %1 muxer").arg(QLatin1String(format)), r));
        return false;
    }
    AVStream* stream = avformat_new_stream(m_ctx, nullptr);
    m_held = av_packet_alloc();
    if (!stream || !m_held) {
        release();
        setError(error, QStringLiteral("out of memory"));
        return false;
    }
    stream->time_base = kMicroseconds;
    AVCodecParameters* par = stream->codecpar;
    par->codec_type = AVMEDIA_TYPE_VIDEO;
    par->codec_id = id;
    par->width = initialSize.width();
    par->height = initialSize.height();
    const QByteArray comment = QByteArrayLiteral("Recorded by scrcpy_pro ") + kAppVersion;
    av_dict_set(&m_ctx->metadata, "comment", comment.constData(), 0);

    r = avio_open(&m_ctx->pb, url.constData(), AVIO_FLAG_WRITE);
    if (r < 0) {
        release();
        setError(error, avError(QStringLiteral("cannot create %1").arg(native), r));
        return false;
    }
    return true;
}

bool Recorder::write(const proto::Packet& raw, QString* error)
{
    if (!m_ctx) {
        setError(error, QStringLiteral("recorder not open"));
        return false;
    }
    proto::Packet p = raw;
    if (p.header.config) {
        if (!m_headerWritten && m_pending.isEmpty())
            m_extradata = p.data;   // the latest config before the first key frame
        m_merger.merge(p);          // held back, prepended to the next packet (in-band SPS)
        return true;
    }
    m_merger.merge(p);

    if (!m_headerWritten) {
        if (m_extradata.isEmpty() || (!p.header.keyFrame && m_pending.isEmpty())) {
            ++m_dropped;   // undecodable without a config and a key frame first
            return true;
        }
        if (!m_audioKnown) {   // the header needs the audio parameters: keep the video until then
            m_pending.append(p);
            m_pendingBytes += p.data.size();
            if (m_pendingBytes <= kMaxPendingBytes)
                return true;
            m_audioKnown = true;
            m_audioNote = QStringLiteral("the device's audio did not start in time");
            return flushPending(error);
        }
        if (!writeHeader(error)) {
            fail();
            return false;
        }
        m_ptsOrigin = p.header.ptsUs;
    }
    return writeVideo(p, error);
}

// Header, then the video that waited for setAudio().
bool Recorder::flushPending(QString* error)
{
    if (m_pending.isEmpty())
        return true;
    if (!writeHeader(error)) {
        fail();
        return false;
    }
    const QList<proto::Packet> pending = std::exchange(m_pending, {});
    m_pendingBytes = 0;
    m_ptsOrigin = pending.first().header.ptsUs;
    for (const proto::Packet& p : pending)
        if (!writeVideo(p, error))
            return false;
    return true;
}

void Recorder::fail()
{
    const bool stub = !m_headerWritten;
    release();
    if (stub)
        QFile::remove(m_path);   // like close() with nothing recorded: no unplayable stub
}

bool Recorder::setAudio(quint32 codecId, const QByteArray& extradata, QString* error)
{
    if (!m_ctx || m_audioKnown)
        return true;
    m_audioKnown = true;
    AVCodecID id = AV_CODEC_ID_NONE;
    if (codecId == proto::kCodecOpus) {
        id = AV_CODEC_ID_OPUS;
    } else if (codecId == proto::kCodecRaw) {
        if (m_container == Container::Mkv)
            id = AV_CODEC_ID_PCM_S16LE;
        else
            m_audioNote = QStringLiteral("an .mp4 file cannot hold uncompressed audio (use .mkv)");
    } else if (codecId != 0) {
        m_audioNote = QStringLiteral("%1 audio cannot be recorded").arg(proto::codecName(codecId));
    }
    if (id != AV_CODEC_ID_NONE) {
        AVStream* stream = avformat_new_stream(m_ctx, nullptr);
        uint8_t* extra = extradata.isEmpty() ? nullptr
                                             : static_cast<uint8_t*>(av_mallocz(size_t(extradata.size()) + AV_INPUT_BUFFER_PADDING_SIZE));
        if (!stream || (!extradata.isEmpty() && !extra)) {
            av_free(extra);
            fail();
            setError(error, QStringLiteral("out of memory"));
            return false;
        }
        stream->time_base = kMicroseconds;
        AVCodecParameters* par = stream->codecpar;
        par->codec_type = AVMEDIA_TYPE_AUDIO;
        par->codec_id = id;
        par->sample_rate = 48000;
        av_channel_layout_default(&par->ch_layout, 2);
        if (id == AV_CODEC_ID_PCM_S16LE) {
            par->format = AV_SAMPLE_FMT_S16;
            par->bits_per_coded_sample = 16;
            par->block_align = 4;
            par->bit_rate = 48000 * 4 * 8;
        }
        if (extra) {
            std::memcpy(extra, extradata.constData(), size_t(extradata.size()));
            par->extradata = extra;
            par->extradata_size = int(extradata.size());
        }
        m_audioStream = stream->index;
        m_audioCodec = codecId;
    }
    return flushPending(error);
}

bool Recorder::writeAudio(const proto::Packet& raw, QString* error)
{
    if (!m_ctx || m_audioStream < 0 || !m_headerWritten || raw.header.config || raw.data.isEmpty())
        return true;
    if (raw.header.ptsUs < m_ptsOrigin)
        return true;   // sound from before the first picture
    AVPacket* packet = av_packet_alloc();
    if (!packet || av_new_packet(packet, int(raw.data.size())) < 0) {
        av_packet_free(&packet);
        release();
        setError(error, QStringLiteral("out of memory"));
        return false;
    }
    std::memcpy(packet->data, raw.data.constData(), size_t(raw.data.size()));
    packet->pts = raw.header.ptsUs - m_ptsOrigin;
    packet->dts = packet->pts;
    packet->duration = m_audioCodec == proto::kCodecRaw ? raw.data.size() / 4 * 1000000 / 48000
                                                        : AudioDecoder::opusPacketDurationUs(raw.data);
    packet->stream_index = m_audioStream;
    packet->flags |= AV_PKT_FLAG_KEY;
    av_packet_rescale_ts(packet, kMicroseconds, m_ctx->streams[m_audioStream]->time_base);
    if (m_lastAudioPts != AV_NOPTS_VALUE && packet->pts <= m_lastAudioPts)
        packet->pts = packet->dts = m_lastAudioPts + 1;
    m_lastAudioPts = packet->pts;
    const int r = av_interleaved_write_frame(m_ctx, packet);
    av_packet_free(&packet);
    if (r < 0) {
        release();
        setError(error, avError(QStringLiteral("cannot write to %1").arg(QDir::toNativeSeparators(m_path)), r));
        return false;
    }
    ++m_audioPackets;
    return true;
}

bool Recorder::writeVideo(const proto::Packet& p, QString* error)
{
    AVPacket* next = av_packet_alloc();
    if (!next || av_new_packet(next, int(p.data.size())) < 0) {
        av_packet_free(&next);
        release();
        setError(error, QStringLiteral("out of memory"));
        return false;
    }
    std::memcpy(next->data, p.data.constData(), size_t(p.data.size()));
    next->pts = p.header.ptsUs - m_ptsOrigin;
    next->dts = next->pts;
    next->stream_index = 0;
    if (p.header.keyFrame)
        next->flags |= AV_PKT_FLAG_KEY;

    // The held packet's duration is known now (scrcpy recorder.c: written one packet late).
    const bool ok = writeHeld(m_held->data ? next->pts - m_held->pts : 0, error);
    if (ok)
        av_packet_move_ref(m_held, next);
    av_packet_free(&next);
    if (!ok) {
        release();
        return false;
    }
    if (m_ctx->pb)
        m_bytes = avio_tell(m_ctx->pb);
    return true;
}

bool Recorder::writeHeader(QString* error)
{
    AVCodecParameters* par = m_ctx->streams[0]->codecpar;
    const int size = int(m_extradata.size());
    par->extradata = static_cast<uint8_t*>(av_mallocz(size_t(size) + AV_INPUT_BUFFER_PADDING_SIZE));
    if (!par->extradata) {
        setError(error, QStringLiteral("out of memory"));
        return false;
    }
    std::memcpy(par->extradata, m_extradata.constData(), size_t(size));
    par->extradata_size = size;
    const int r = avformat_write_header(m_ctx, nullptr);
    if (r < 0) {
        setError(error, avError(QStringLiteral("cannot write the header of %1").arg(QDir::toNativeSeparators(m_path)), r));
        return false;
    }
    m_headerWritten = true;
    return true;
}

bool Recorder::writeHeld(qint64 durationUs, QString* error)
{
    if (!m_held || !m_held->data)
        return true;   // nothing held yet
    AVStream* stream = m_ctx->streams[0];
    m_held->duration = qMax<qint64>(durationUs, 0);
    av_packet_rescale_ts(m_held, kMicroseconds, stream->time_base);
    // A coarser muxer time base (matroska: ms) can map two packets to one tick: keep it increasing.
    if (m_lastPts != AV_NOPTS_VALUE && m_held->pts <= m_lastPts) {
        m_held->pts = ++m_lastPts;
        m_held->dts = m_held->pts;
    } else {
        m_lastPts = m_held->pts;
    }
    const int r = av_interleaved_write_frame(m_ctx, m_held);   // takes the reference: m_held is blank after
    av_packet_unref(m_held);
    if (r < 0) {
        setError(error, avError(QStringLiteral("cannot write to %1").arg(QDir::toNativeSeparators(m_path)), r));
        return false;
    }
    ++m_packets;
    return true;
}

bool Recorder::close(QString* error)
{
    if (!m_ctx)
        return true;
    if (!m_headerWritten && !m_pending.isEmpty()) {   // the stream ended before setAudio(): video only
        m_audioKnown = true;
        m_audioNote = QStringLiteral("the device's audio did not start in time");
        if (!flushPending(error))
            return false;
    }
    bool ok = true;
    if (m_headerWritten) {
        QString lastError;
        if (!writeHeld(kLastPacketDurationUs, &lastError)) {
            // Like scrcpy: no later frame depends on the last one, the file stays valid.
            ok = false;
            setError(error, lastError);
        }
        const int r = av_write_trailer(m_ctx);
        if (r < 0) {
            ok = false;
            setError(error, avError(QStringLiteral("cannot finish %1").arg(QDir::toNativeSeparators(m_path)), r));
        }
    }
    release();
    if (m_headerWritten)
        m_bytes = QFileInfo(m_path).size();
    else
        QFile::remove(m_path);   // no key frame arrived: an empty, unplayable file
    return ok;
}

void Recorder::release()
{
    if (m_ctx) {
        if (m_ctx->pb)
            avio_closep(&m_ctx->pb);
        avformat_free_context(m_ctx);   // frees the stream's extradata
        m_ctx = nullptr;
    }
    av_packet_free(&m_held);
}

qint64 Recorder::bytesWritten() const { return m_bytes; }
int Recorder::packetsWritten() const { return m_packets; }
int Recorder::audioPacketsWritten() const { return m_audioPackets; }
bool Recorder::hasAudio() const { return m_audioStream >= 0; }
QString Recorder::audioNote() const { return m_audioNote; }
int Recorder::droppedPackets() const { return m_dropped; }
bool Recorder::isOpen() const { return m_ctx != nullptr; }
QString Recorder::path() const { return m_path; }

QString Recorder::suggestedName(const QString& dir, const QString& serial, Container c)
{
    QString safe = serial;
    for (QChar& ch : safe)
        if (QStringLiteral(":\\/*?\"<>|").contains(ch) || ch.unicode() < 0x20)
            ch = QLatin1Char('-');
    const QString stamp = QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd_HH-mm-ss"));
    const QString ext = c == Container::Mp4 ? QStringLiteral("mp4") : QStringLiteral("mkv");
    return QDir(dir).filePath(QStringLiteral("scrcpy-%1-%2.%3").arg(safe, stamp, ext));
}

QString Recorder::pathForAttempt(const QString& base, int attempt)
{
    if (base.isEmpty() || attempt <= 0)
        return base;
    const QFileInfo fi(base);
    const QString suffix = fi.suffix().isEmpty() ? QString() : QLatin1Char('.') + fi.suffix();
    // Nobody is asked about these names, so never one that exists (e.g. left by an earlier
    // recording to the same base name): "-reconnect1", then "-reconnect1-2", "-reconnect1-3", ...
    const QString stem = QStringLiteral("%1-reconnect%2").arg(fi.completeBaseName()).arg(attempt);
    QString path = QDir(fi.path()).filePath(stem + suffix);
    for (int n = 2; QFileInfo::exists(path); ++n)
        path = QDir(fi.path()).filePath(QStringLiteral("%1-%2%3").arg(stem).arg(n).arg(suffix));
    return path;
}

Recorder::Container Recorder::containerForPath(const QString& path)
{
    return QFileInfo(path).suffix().compare(QLatin1String("mp4"), Qt::CaseInsensitive) == 0 ? Container::Mp4
                                                                                           : Container::Mkv;
}

} // namespace sp
