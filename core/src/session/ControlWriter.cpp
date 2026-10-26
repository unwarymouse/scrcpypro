#include "sp/session/ControlWriter.h"

#include <QMutexLocker>

#include <algorithm>

namespace sp {

ControlWriter::ControlWriter(net::Socket control, QObject* parent)
    : QObject(parent), m_socket(std::move(control))
{
}

ControlWriter::~ControlWriter() = default;

void ControlWriter::enqueue(const QByteArray& msg, bool droppable, quint64 coalesceKey)
{
    if (msg.isEmpty())
        return;
    QMutexLocker lock(&m_mutex);
    if (m_stopping)
        return;

    // Coalesce with the newest queued droppable message of the same key, but never across a
    // non-droppable one (a MOVE must not jump over the DOWN/UP that follows it).
    if (droppable && coalesceKey != 0) {
        for (auto it = m_queue.rbegin(); it != m_queue.rend() && it->droppable; ++it) {
            if (it->key == coalesceKey) {
                it->msg = msg;
                return;
            }
        }
    }

    if (int(m_queue.size()) >= kQueueCap) {
        auto oldest = std::find_if(m_queue.begin(), m_queue.end(), [](const Entry& e) { return e.droppable; });
        if (oldest != m_queue.end())
            m_queue.erase(oldest);
        else if (droppable)
            return;   // only non-droppable messages queued: the new droppable one goes
    }
    m_queue.push_back(Entry{msg, droppable, droppable ? coalesceKey : 0});
    m_wake.wakeOne();
}

net::Socket* ControlWriter::socket()
{
    return &m_socket;
}

int ControlWriter::queuedCount() const
{
    QMutexLocker lock(&m_mutex);
    return int(m_queue.size());
}

void ControlWriter::run()
{
    for (;;) {
        QByteArray msg;
        {
            QMutexLocker lock(&m_mutex);
            while (m_queue.empty() && !m_stopping)
                m_wake.wait(&m_mutex);
            if (m_stopping)
                break;
            msg = std::move(m_queue.front().msg);
            m_queue.pop_front();
        }
        if (!m_socket.sendAll(msg.constData(), int(msg.size()))) {
            QMutexLocker lock(&m_mutex);
            const bool error = !m_stopping;
            m_stopping = true;   // later enqueue() calls are dropped
            m_queue.clear();
            lock.unlock();
            emit finished(error);
            return;
        }
    }
    {
        QMutexLocker lock(&m_mutex);
        m_queue.clear();
    }
    emit finished(false);
}

void ControlWriter::stop()
{
    {
        QMutexLocker lock(&m_mutex);
        m_stopping = true;
        m_queue.clear();
        m_wake.wakeAll();
    }
    m_socket.shutdown();
}

} // namespace sp
