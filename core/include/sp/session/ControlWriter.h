#pragma once

#include "sp/net/Socket.h"

#include <QByteArray>
#include <QMutex>
#include <QObject>
#include <QWaitCondition>

#include <deque>

namespace sp {

// The C thread: serialises control messages (PROTO §E) onto the control socket.
//
// The owner creates it on the GUI thread with the connected control socket, calls moveToThread(C),
// connects C's started() to run() and finished() to C's quit() (direct). run() blocks on a wait
// condition and sendAll()s each queued message until stop() or a send error; it always ends with
// exactly one finished().
//
// Queue policy (scrcpy controller.c, RENDER §3.4): at most kQueueCap messages. When the queue is
// full a new message evicts the oldest *droppable* one (touch move, scroll, hover); a droppable
// message is itself dropped when every queued message is non-droppable; a non-droppable message is
// never dropped (the queue may then exceed the cap). Coalescing: a droppable message with a
// non-zero coalesceKey (one per pointer) replaces the newest queued droppable message with the same
// key, as long as no non-droppable message was queued after it (DOWN/UP order is preserved).
//
// The socket is owned here; socket() lets the X thread (DeviceMessageReader) read from the same
// descriptor. The owner keeps this object alive until both the C and X threads have finished.
class ControlWriter : public QObject
{
    Q_OBJECT

public:
    static constexpr int kQueueCap = 60;

    explicit ControlWriter(net::Socket control, QObject* parent = nullptr);
    ~ControlWriter() override;

    // Thread-safe. Ignored after stop().
    void enqueue(const QByteArray& msg, bool droppable, quint64 coalesceKey = 0);

    // The control socket (for the X reader: reads only). Valid for this object's lifetime.
    net::Socket* socket();

    int queuedCount() const;   // any thread (tests, stats)

public slots:
    void run();
    // Thread-safe; call it DIRECTLY (C is blocked in run()). Wakes the wait and shuts the socket
    // down (which also wakes a blocked sendAll and the X reader on the same socket).
    void stop();

signals:
    void finished(bool error);   // error = a send failed before stop()

private:
    struct Entry
    {
        QByteArray msg;
        bool droppable = false;
        quint64 key = 0;
    };

    net::Socket m_socket;
    mutable QMutex m_mutex;
    QWaitCondition m_wake;
    std::deque<Entry> m_queue;
    bool m_stopping = false;
};

} // namespace sp
