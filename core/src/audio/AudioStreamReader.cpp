#include "sp/audio/AudioStreamReader.h"

#include "sp/protocol/Constants.h"
#include "sp/protocol/FrameHeader.h"

#include <QtEndian>

namespace sp {

AudioStreamReader::AudioStreamReader(net::Socket audio, QObject* parent)
    : QObject(parent)
    , m_socket(std::move(audio))
{
}

AudioStreamReader::~AudioStreamReader() = default;

void AudioStreamReader::run()
{
    uchar idBytes[4];
    if (!m_socket.recvAll(idBytes, 4))
        return finishShortRead();
    const quint32 codecId = qFromBigEndian<quint32>(idBytes);
    switch (codecId) {
    case proto::kCodecDisabled:
        emit finished(false, QStringLiteral("the device cannot capture audio (it needs Android 11 or newer)"));
        return;
    case proto::kCodecError:
        emit finished(true, QStringLiteral("the device could not start audio capture"));
        return;
    case proto::kCodecRaw:
        break;
    default:
        emit finished(true, QStringLiteral("unexpected audio codec %1").arg(proto::codecName(codecId)));
        return;
    }
    emit started();

    for (;;) {
        uchar header[proto::kFrameHeaderLen];
        if (!m_socket.recvAll(header, proto::kFrameHeaderLen))
            return finishShortRead();
        const proto::FrameHeader h = proto::FrameHeader::parse(header);
        if (h.size == 0 || h.size > kMaxPacketSize) {
            emit finished(true, QStringLiteral("invalid audio packet size %1").arg(h.size));
            return;
        }
        QByteArray data(qsizetype(h.size), Qt::Uninitialized);
        if (!m_socket.recvAll(data.data(), int(h.size)))
            return finishShortRead();
        if (h.config)   // raw PCM has no config packets; never play one as sound
            continue;
        data.truncate(data.size() - data.size() % kBytesPerFrame);
        if (!data.isEmpty())
            emit pcm(data);
    }
}

void AudioStreamReader::stop()
{
    m_stopRequested = true;
    m_socket.shutdown();
}

void AudioStreamReader::finishShortRead()
{
    if (m_stopRequested.load())
        emit finished(false, QStringLiteral("stopped"));
    else
        emit finished(true, QStringLiteral("connection closed"));
}

} // namespace sp
