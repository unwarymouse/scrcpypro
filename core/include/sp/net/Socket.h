#pragma once

#include <QString>
#include <QtGlobal>

#include <atomic>
#include <cstdint>
#include <mutex>
#include <optional>

namespace sp::net {

// Blocking IPv4 TCP socket for worker threads (raw Winsock / BSD sockets, no Qt event loop).
//
// Movable, not copyable. Exactly one thread drives I/O on each direction, but shutdown() and
// close() may be called from ANY thread: they wake a recvAll/recvSome/accept/connect blocked in
// another thread (scrcpy-client-flow.md §10 step 3). recv and send paths share nothing mutable
// except the descriptor (an atomic) and lastError (mutex-guarded), so one thread may recvSome()
// while another sendAll()s on the same socket.
//
// shutdown() is sticky: the object is spent and every later call fails fast (make a new Socket).
// close() just releases the descriptor; connect()/listen() may be called again afterwards.
//
// Hosts are dotted IPv4 strings or "localhost" (mapped to 127.0.0.1 without DNS).
class Socket
{
public:
    Socket();
    ~Socket();
    Socket(Socket&& other) noexcept;
    Socket& operator=(Socket&& other) noexcept;
    Socket(const Socket&) = delete;
    Socket& operator=(const Socket&) = delete;

    // WSAStartup once per process (no-op on POSIX). Safe to call any number of times; every
    // constructor calls it, so callers never need to.
    static bool initialize();

    // Adopts an already-open native descriptor (tests / fake-server plumbing).
    static Socket fromFd(int fd);

    bool connect(const QString& host, quint16 port, int timeoutMs);
    bool listen(const QString& host, quint16 port, int backlog);  // bind failure -> false (port in use)
    std::optional<Socket> accept(int timeoutMs);                  // nullopt on timeout/error/interrupt
    bool recvAll(void* buf, int len, int timeoutMs = -1);         // false on EOF/error/timeout/interrupt
    int recvSome(void* buf, int maxLen, int timeoutMs = -1);      // >0 bytes, 0 EOF, -1 error/timeout
    bool sendAll(const void* buf, int len);
    void setNoDelay(bool on);

    void shutdown();  // wake blocked calls in other threads; sticky
    void close();     // release the descriptor (also wakes blocked calls); not sticky

    bool isOpen() const;
    QString lastError() const;
    int fd() const;  // native descriptor, -1 when closed (a Windows SOCKET fits in int in practice)

private:
    void setError(const QString& message) const;
    void setSystemError(const char* what) const;
    void releaseFd();
    void releaseFdLocked();

    std::atomic<std::intptr_t> m_fd{-1};  // native SOCKET / int; -1 == invalid on both
    std::atomic<bool> m_interrupted{false};
    std::mutex m_closeMutex;  // serializes shutdown()/close() only; never held across blocking I/O
    mutable std::mutex m_errorMutex;
    mutable QString m_lastError;
};

}  // namespace sp::net
