#include "sp/session/DeviceMessageReader.h"

#include "sp/protocol/DeviceMessage.h"

namespace sp {

DeviceMessageReader::DeviceMessageReader(net::Socket* sharedControl, QObject* parent)
    : QObject(parent), m_socket(sharedControl)
{
}

DeviceMessageReader::~DeviceMessageReader() = default;

void DeviceMessageReader::run()
{
    if (!m_socket) {
        emit finished(true);
        return;
    }
    proto::DeviceMessageParser parser;
    QByteArray chunk(kReadChunk, Qt::Uninitialized);
    for (;;) {
        const int n = m_socket->recvSome(chunk.data(), kReadChunk);
        if (n <= 0) {
            emit finished(n < 0 && !m_stopRequested.load());
            return;
        }
        parser.append(QByteArray(chunk.constData(), n));
        // Drain after every append: the 256 KiB cap is checked at append time.
        while (std::optional<proto::DeviceMessage> msg = parser.next()) {
            switch (msg->type) {
            case proto::DeviceMsgType::Clipboard:
                emit clipboard(msg->text);
                break;
            case proto::DeviceMsgType::AckClipboard:
                emit ackClipboard(msg->sequence);
                break;
            case proto::DeviceMsgType::UhidOutput:
                emit uhidOutput(msg->id, msg->data);
                break;
            }
        }
        if (parser.failed()) {
            emit finished(!m_stopRequested.load());
            return;
        }
    }
}

void DeviceMessageReader::stop()
{
    m_stopRequested = true;
    if (m_socket)
        m_socket->shutdown();
}

} // namespace sp
