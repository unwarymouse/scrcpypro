#pragma once

#include "sp/net/Socket.h"

#include <QByteArray>
#include <QObject>
#include <QString>

#include <atomic>

namespace sp {

// The X thread: reads device messages (PROTO §F) from the control socket and re-emits them.
//
// Reads only; the socket belongs to the ControlWriter, which may sendAll() on it from the C
// thread at the same time (net::Socket allows one reader + one writer). The owner guarantees the
// socket outlives run(). Pattern as for VideoStreamReader: moveToThread(X), started -> run,
// finished -> X quit (direct). run() loops recvSome() -> DeviceMessageParser until EOF, an error,
// a protocol error or stop(); it always ends with exactly one finished().
class DeviceMessageReader : public QObject
{
    Q_OBJECT

public:
    static constexpr int kReadChunk = 1 << 16;

    explicit DeviceMessageReader(net::Socket* sharedControl /* reads only */, QObject* parent = nullptr);
    ~DeviceMessageReader() override;

public slots:
    // finished(error): stop() or EOF -> false; a socket error before stop() or an unparsable
    // message (unknown type, > 256 KiB) -> true.
    void run();
    // Thread-safe; call it DIRECTLY. Shuts the shared socket down (sticky: also ends the C thread).
    void stop();

signals:
    void clipboard(const QString& text);
    void ackClipboard(quint64 seq);
    void uhidOutput(quint16 id, const QByteArray& data);
    void finished(bool error);

private:
    net::Socket* m_socket;
    std::atomic<bool> m_stopRequested{false};
};

} // namespace sp
