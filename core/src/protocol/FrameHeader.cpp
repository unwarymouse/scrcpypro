#include "sp/protocol/FrameHeader.h"

#include <QtEndian>

namespace sp::proto {

CodecMeta CodecMeta::parse(const uchar* p12)
{
    CodecMeta m;
    m.codecId = qFromBigEndian<quint32>(p12);
    m.width = qFromBigEndian<quint32>(p12 + 4);
    m.height = qFromBigEndian<quint32>(p12 + 8);
    return m;
}

FrameHeader FrameHeader::parse(const uchar* p12)
{
    const quint64 word = qFromBigEndian<quint64>(p12);
    FrameHeader h;
    h.config = (word & kFlagConfig) != 0;
    h.keyFrame = (word & kFlagKeyFrame) != 0;
    h.ptsUs = qint64(word & kPtsMask);
    h.size = qFromBigEndian<quint32>(p12 + 8);
    return h;
}

QByteArray FrameHeader::serialize() const
{
    quint64 word = quint64(ptsUs) & kPtsMask;
    if (config)
        word |= kFlagConfig;
    if (keyFrame)
        word |= kFlagKeyFrame;
    QByteArray b(kFrameHeaderLen, Qt::Uninitialized);
    auto* p = reinterpret_cast<uchar*>(b.data());
    qToBigEndian(word, p);
    qToBigEndian(size, p + 8);
    return b;
}

bool PacketMerger::merge(Packet& p)
{
    if (p.header.config) {
        m_config = p.data; // a newer config replaces an unconsumed one (packet_merger.c:23-33)
        m_hasConfig = true;
        return false;
    }
    if (m_hasConfig) {
        p.data.prepend(m_config);
        p.header.size = quint32(p.data.size());   // documented in the header: size follows the merged data
        m_config.clear();
        m_hasConfig = false;
    }
    return true;
}

bool PacketMerger::hasPendingConfig() const
{
    return m_hasConfig;
}

} // namespace sp::proto
