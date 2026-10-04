#include "sp/video/VideoStreamReader.h"

#include "sp/protocol/Constants.h"

namespace sp {

VideoStreamReader::VideoStreamReader(net::Socket video, QObject* parent)
    : QObject(parent), m_socket(std::move(video))
{
    qRegisterMetaType<sp::proto::CodecMeta>();
    qRegisterMetaType<sp::proto::Packet>();
}

VideoStreamReader::~VideoStreamReader() = default;

quint64 VideoStreamReader::bytesReceived() const
{
    return m_bytesReceived.load(std::memory_order_relaxed);
}

void VideoStreamReader::run()
{
    uchar metaBytes[proto::kCodecMetaLen];
    if (!readExact(metaBytes, proto::kCodecMetaLen))
        return finishShortRead();
    const proto::CodecMeta meta = proto::CodecMeta::parse(metaBytes);
    switch (meta.codecId) {
    case proto::kCodecDisabled:
        emit finished(true, QStringLiteral("video disabled by device"));
        return;
    case proto::kCodecError:
        emit finished(true, QStringLiteral("device configuration error"));
        return;
    case proto::kCodecH264:
    case proto::kCodecH265:
    case proto::kCodecAV1:
        break;
    default:
        emit finished(true, QStringLiteral("unsupported codec %1").arg(proto::codecName(meta.codecId)));
        return;
    }
    emit codecMeta(meta);

    // scrcpy merges config packets for H.264/H.265 only (demuxer.c must_merge_config_packet).
    const bool mergeConfig = meta.codecId != proto::kCodecAV1;
    for (;;) {
        uchar header[proto::kFrameHeaderLen];
        if (!readExact(header, proto::kFrameHeaderLen))
            return finishShortRead();
        proto::Packet p;
        p.header = proto::FrameHeader::parse(header);
        if (p.header.size == 0 || p.header.size > kMaxPacketSize) {
            emit finished(true, QStringLiteral("invalid packet size %1").arg(p.header.size));
            return;
        }
        p.data.resize(qsizetype(p.header.size));
        if (!readExact(p.data.data(), int(p.header.size)))
            return finishShortRead();
        emit rawPacket(p);  // before the merge: a config packet is consumed by it
        if (!mergeConfig || m_merger.merge(p))
            emit packet(p);
    }
}

void VideoStreamReader::stop()
{
    m_stopRequested = true;
    m_socket.shutdown();
}

bool VideoStreamReader::readExact(void* buf, int len)
{
    if (!m_socket.recvAll(buf, len))
        return false;
    m_bytesReceived.fetch_add(quint64(len), std::memory_order_relaxed);
    return true;
}

void VideoStreamReader::finishShortRead()
{
    if (m_stopRequested.load())
        emit finished(false, QStringLiteral("stopped"));
    else
        emit finished(true, QStringLiteral("connection closed"));
}

} // namespace sp
