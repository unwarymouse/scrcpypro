#include "sp/protocol/DeviceMessage.h"

#include <QtEndian>

namespace sp::proto {

namespace {

const uchar* at(const QByteArray& b, qsizetype offset)
{
    return reinterpret_cast<const uchar*>(b.constData()) + offset;
}

} // namespace

void DeviceMessageParser::append(const QByteArray& bytes)
{
    if (m_failed)
        return;
    m_buffer.append(bytes);
    if (m_buffer.size() > kMaxBuffered) {
        m_failed = true;
        m_buffer.clear();
    }
}

std::optional<DeviceMessage> DeviceMessageParser::next()
{
    if (m_failed || m_buffer.isEmpty())
        return std::nullopt;

    const qsizetype avail = m_buffer.size();
    DeviceMessage msg{DeviceMsgType(quint8(m_buffer[0])), {}, 0, 0, {}};
    qsizetype consumed = 0;

    switch (msg.type) {
    case DeviceMsgType::Clipboard: { // [0]=0; [1..4] len u32; [5..] UTF-8
        if (avail < 5)
            return std::nullopt;
        const quint32 len = qFromBigEndian<quint32>(at(m_buffer, 1));
        if (quint64(len) > quint64(kMaxBuffered - 5)) {   // can never fit: fail now instead of stalling
            m_failed = true;
            m_buffer.clear();
            return std::nullopt;
        }
        if (quint64(avail - 5) < len)
            return std::nullopt;
        msg.text = QString::fromUtf8(m_buffer.constData() + 5, qsizetype(len));
        consumed = 5 + qsizetype(len);
        break;
    }
    case DeviceMsgType::AckClipboard: // [0]=1; [1..8] sequence u64
        if (avail < 9)
            return std::nullopt;
        msg.sequence = qFromBigEndian<quint64>(at(m_buffer, 1));
        consumed = 9;
        break;
    case DeviceMsgType::UhidOutput: { // [0]=2; [1..2] id u16; [3..4] size u16; [5..] data
        if (avail < 5)
            return std::nullopt;
        msg.id = qFromBigEndian<quint16>(at(m_buffer, 1));
        const quint16 size = qFromBigEndian<quint16>(at(m_buffer, 3));
        if (avail - 5 < size)
            return std::nullopt;
        msg.data = m_buffer.mid(5, size);
        consumed = 5 + size;
        break;
    }
    default:
        m_failed = true;
        m_buffer.clear();
        return std::nullopt;
    }

    m_buffer.remove(0, consumed);
    return msg;
}

bool DeviceMessageParser::failed() const
{
    return m_failed;
}

qsizetype DeviceMessageParser::buffered() const
{
    return m_buffer.size();
}

} // namespace sp::proto
