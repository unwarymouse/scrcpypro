#include "sp/net/Socket.h"

#ifdef _WIN32
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  include <winsock2.h>
#  include <ws2tcpip.h>
#  include <mstcpip.h>
#else
#  include <arpa/inet.h>
#  include <cerrno>
#  include <fcntl.h>
#  include <netinet/in.h>
#  include <netinet/tcp.h>
#  include <poll.h>
#  include <sys/socket.h>
#  include <unistd.h>
#endif

#include <QByteArray>

#include <algorithm>
#include <chrono>
#include <climits>

// Waking a call blocked in another thread (scrcpy util/net.c net_interrupt): on Linux
// shutdown(SHUT_RDWR) wakes recv/accept/poll; on Windows and macOS it does not, so the
// descriptor is closed instead (and the wrapper tolerates it vanishing under the blocked call).
#if defined(_WIN32) || defined(__APPLE__)
#  define SP_INTERRUPT_BY_CLOSE 1
#else
#  define SP_INTERRUPT_BY_CLOSE 0
#endif

namespace sp::net {

namespace {

#ifdef _WIN32
using Native = SOCKET;
const Native kInvalid = INVALID_SOCKET;
int lastErrno() { return WSAGetLastError(); }
bool wouldBlock(int e) { return e == WSAEWOULDBLOCK; }
bool interruptedCall(int) { return false; }  // Winsock has no EINTR for these calls
int closeNative(Native s) { return ::closesocket(s); }
constexpr int kTimeoutError = WSAETIMEDOUT;
#else
using Native = int;
constexpr Native kInvalid = -1;
int lastErrno() { return errno; }
bool wouldBlock(int e) { return e == EINPROGRESS || e == EWOULDBLOCK || e == EAGAIN; }
bool interruptedCall(int e) { return e == EINTR; }
int closeNative(Native s) { return ::close(s); }
constexpr int kTimeoutError = ETIMEDOUT;
#endif

// Stored as intptr_t so the header stays free of platform headers; -1 maps to INVALID_SOCKET.
Native toNative(std::intptr_t v) { return static_cast<Native>(v); }
std::intptr_t fromNative(Native s) { return s == kInvalid ? -1 : static_cast<std::intptr_t>(s); }

using Clock = std::chrono::steady_clock;

// Milliseconds left until `deadline`, or -1 (infinite) when there is no deadline.
int remainingMs(bool hasDeadline, Clock::time_point deadline)
{
    if (!hasDeadline)
        return -1;
    const auto left = std::chrono::duration_cast<std::chrono::milliseconds>(deadline - Clock::now()).count();
    return int(std::clamp<long long>(left, 0, INT_MAX));
}

bool setBlocking(Native s, bool blocking)
{
#ifdef _WIN32
    u_long nonBlocking = blocking ? 0 : 1;
    return ::ioctlsocket(s, FIONBIO, &nonBlocking) == 0;
#else
    const int flags = ::fcntl(s, F_GETFL, 0);
    if (flags < 0)
        return false;
    return ::fcntl(s, F_SETFL, blocking ? (flags & ~O_NONBLOCK) : (flags | O_NONBLOCK)) == 0;
#endif
}

enum class Wait { Read, Write };

// 1 = ready, 0 = timed out, -1 = error. timeoutMs < 0 waits forever.
int waitFor(Native s, Wait what, int timeoutMs)
{
#ifdef _WIN32
    fd_set rset, wset, eset;
    FD_ZERO(&rset);
    FD_ZERO(&wset);
    FD_ZERO(&eset);
    if (what == Wait::Read)
        FD_SET(s, &rset);
    else {
        FD_SET(s, &wset);
        FD_SET(s, &eset);  // a failed non-blocking connect is reported here on Windows
    }
    timeval tv{};
    if (timeoutMs >= 0) {
        tv.tv_sec = timeoutMs / 1000;
        tv.tv_usec = (timeoutMs % 1000) * 1000;
    }
    const int r = ::select(0, &rset, &wset, &eset, timeoutMs >= 0 ? &tv : nullptr);
    return r > 0 ? 1 : (r == 0 ? 0 : -1);
#else
    const bool hasDeadline = timeoutMs >= 0;
    const Clock::time_point deadline = Clock::now() + std::chrono::milliseconds(hasDeadline ? timeoutMs : 0);
    for (;;) {
        pollfd p{};
        p.fd = s;
        p.events = what == Wait::Read ? POLLIN : POLLOUT;
        const int r = ::poll(&p, 1, remainingMs(hasDeadline, deadline));
        if (r < 0 && errno == EINTR)
            continue;
        return r > 0 ? 1 : (r == 0 ? 0 : -1);
    }
#endif
}

bool parseHost(const QString& host, sockaddr_in& addr, quint16 port)
{
    addr = sockaddr_in{};
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    const QByteArray ascii =
        host.compare(QLatin1String("localhost"), Qt::CaseInsensitive) == 0 ? QByteArray("127.0.0.1") : host.toLatin1();
    return ::inet_pton(AF_INET, ascii.constData(), &addr.sin_addr) == 1;
}

// TCP "self-connect": a connect to a local port nobody listens on can pick that very port as its
// own ephemeral port and connect to itself (simultaneous open). It then holds the port, so the
// server that was about to listen there fails to bind. Seen with the fake server in the tests,
// where the port comes from the same ephemeral range; never a real peer.
bool isSelfConnected(Native s)
{
    sockaddr_in local{}, peer{};
    socklen_t localLen = sizeof local, peerLen = sizeof peer;
    if (::getsockname(s, reinterpret_cast<sockaddr*>(&local), &localLen) != 0
        || ::getpeername(s, reinterpret_cast<sockaddr*>(&peer), &peerLen) != 0)
        return false;
    return local.sin_port == peer.sin_port && local.sin_addr.s_addr == peer.sin_addr.s_addr;
}

// Child processes must not inherit our sockets (scrcpy util/net.c does the same). QProcess on
// Windows creates children with bInheritHandles=TRUE, so every adb process started while a socket
// is open would hold a duplicate handle: close()/shutdown() then neither reach the peer nor wake a
// blocked accept()/recv() until that child exits (a long-running `adb shell` never does).
// Sockets are created non-inheritable atomically where the platform allows it (WSASocketW with
// WSA_FLAG_NO_HANDLE_INHERIT, SOCK_CLOEXEC, accept4) so another thread's process spawn cannot slip
// between creation and the flag; this is the fallback and the belt for accepted Winsock sockets.
bool makeNonInheritable(Native s)
{
#ifdef _WIN32
    return ::SetHandleInformation(reinterpret_cast<HANDLE>(s), HANDLE_FLAG_INHERIT, 0) != 0;
#else
    const int flags = ::fcntl(s, F_GETFD);
    return flags != -1 && ::fcntl(s, F_SETFD, flags | FD_CLOEXEC) == 0;
#endif
}

// Closes `s` without clobbering the error code of the failure that made us give it up.
[[maybe_unused]] void closePreservingError(Native s)
{
#ifdef _WIN32
    const int e = ::WSAGetLastError();
    closeNative(s);
    ::WSASetLastError(e);
#else
    const int e = errno;
    closeNative(s);
    errno = e;
#endif
}

Native newTcpSocket()
{
#ifdef _WIN32
    // WSA_FLAG_OVERLAPPED keeps what ::socket() creates by default.
    Native s = ::WSASocketW(AF_INET, SOCK_STREAM, IPPROTO_TCP, nullptr, 0,
                            WSA_FLAG_OVERLAPPED | WSA_FLAG_NO_HANDLE_INHERIT);
#elif defined(SOCK_CLOEXEC)
    Native s = ::socket(AF_INET, SOCK_STREAM | SOCK_CLOEXEC, IPPROTO_TCP);
#else
    Native s = ::socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s != kInvalid && !makeNonInheritable(s)) {
        closePreservingError(s);
        return kInvalid;
    }
#endif
#ifdef __APPLE__
    if (s != kInvalid) {
        int one = 1;
        ::setsockopt(s, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
    }
#endif
    return s;
}

// accept() with the result non-inheritable: atomically via accept4 where it exists.
Native acceptNonInheritable(Native listener)
{
#if defined(__linux__)
    return ::accept4(listener, nullptr, nullptr, SOCK_CLOEXEC);
#else
    const Native c = ::accept(listener, nullptr, nullptr);
    if (c != kInvalid && !makeNonInheritable(c)) {
        closePreservingError(c);
        return kInvalid;
    }
    return c;
#endif
}

#ifdef _WIN32
// Windows retransmits the SYN after an RST (~2 s before a refused connect fails). Every
// connection we make is to a local adb tunnel, so on loopback fail on the first RST instead.
void disableSynRetransmissions(Native s)
{
    TCP_INITIAL_RTO_PARAMETERS params{};
    params.Rtt = TCP_INITIAL_RTO_UNSPECIFIED_RTT;
    params.MaxSynRetransmissions = TCP_INITIAL_RTO_NO_SYN_RETRANSMISSIONS;
    DWORD bytes = 0;
    ::WSAIoctl(s, SIO_TCP_INITIAL_RTO, &params, sizeof params, nullptr, 0, &bytes, nullptr, nullptr);
}
#endif

}  // namespace

// ---------------------------------------------------------------------------------------------

Socket::Socket()
{
    initialize();
}

Socket::~Socket()
{
    releaseFd();
}

Socket::Socket(Socket&& other) noexcept
    : m_fd(other.m_fd.exchange(-1))
    , m_interrupted(other.m_interrupted.load())
{
    initialize();
    std::lock_guard lock(other.m_errorMutex);
    m_lastError = std::move(other.m_lastError);
}

Socket& Socket::operator=(Socket&& other) noexcept
{
    if (this != &other) {
        releaseFd();
        m_fd.store(other.m_fd.exchange(-1));
        m_interrupted.store(other.m_interrupted.load());
        QString error;
        {
            std::lock_guard lock(other.m_errorMutex);
            error = std::move(other.m_lastError);
        }
        setError(error);
    }
    return *this;
}

bool Socket::initialize()
{
#ifdef _WIN32
    static const bool ok = [] {
        WSADATA data;
        return ::WSAStartup(MAKEWORD(2, 2), &data) == 0;
    }();  // never WSACleanup: sockets may live until process exit
    return ok;
#else
    return true;
#endif
}

Socket Socket::fromFd(int fd)
{
    Socket s;
    if (fd != -1) {
        const Native n = toNative(std::intptr_t(fd));
        // Descriptors handed over by Qt are non-blocking and may be inheritable. Ownership moves to
        // us either way, so a descriptor we cannot prepare is closed rather than leaked.
        if (!setBlocking(n, true) || !makeNonInheritable(n)) {
            s.setSystemError("fromFd");
            closeNative(n);
            return s;
        }
        s.m_fd.store(fromNative(n));
    }
    return s;
}

bool Socket::connect(const QString& host, quint16 port, int timeoutMs)
{
    if (m_interrupted.load()) {
        setError(QStringLiteral("socket was shut down"));
        return false;
    }
    releaseFd();

    sockaddr_in addr;
    if (!parseHost(host, addr, port)) {
        setError(QStringLiteral("invalid IPv4 host: %1").arg(host));
        return false;
    }
    const Native s = newTcpSocket();
    if (s == kInvalid) {
        setSystemError("socket");
        return false;
    }
#ifdef _WIN32
    if (addr.sin_addr.s_addr == htonl(INADDR_LOOPBACK))
        disableSynRetransmissions(s);
#endif
    // Publish before connecting so shutdown() from another thread can abort the wait; then
    // re-check the flag in case shutdown() ran just before the publish.
    m_fd.store(fromNative(s));
    if (m_interrupted.load()) {
        releaseFd();
        setError(QStringLiteral("interrupted"));
        return false;
    }

    auto fail = [this](const char* what, int code) {  // code 0 == interrupted / handle gone
        if (m_interrupted.load() || code == 0)
            setError(QStringLiteral("interrupted"));
        else
            setError(QStringLiteral("%1: %2").arg(QLatin1String(what), qt_error_string(code)));
        releaseFd();
        return false;
    };

    if (timeoutMs < 0) {
        if (::connect(s, reinterpret_cast<const sockaddr*>(&addr), sizeof addr) != 0)
            return fail("connect", lastErrno());
    } else {
        if (!setBlocking(s, false))
            return fail("set non-blocking", lastErrno());
        if (::connect(s, reinterpret_cast<const sockaddr*>(&addr), sizeof addr) != 0) {
            const int e = lastErrno();
            if (!wouldBlock(e))
                return fail("connect", e);
            const int w = waitFor(s, Wait::Write, timeoutMs);
            if (w == 0)
                return fail("connect", kTimeoutError);
            // shutdown() may have closed `s` to wake the wait (Windows/macOS): never touch it again.
            if (m_interrupted.load() || m_fd.load() != fromNative(s))
                return fail("connect", 0);
            if (w < 0)
                return fail("connect wait", lastErrno());
            int soError = 0;
            socklen_t len = sizeof soError;
            if (::getsockopt(s, SOL_SOCKET, SO_ERROR, reinterpret_cast<char*>(&soError), &len) != 0)
                return fail("getsockopt", lastErrno());
            if (soError != 0)
                return fail("connect", soError);
        }
        if (!setBlocking(s, true))
            return fail("set blocking", lastErrno());
    }
    if (m_interrupted.load())
        return fail("connect", 0);
    if (isSelfConnected(s)) {   // nothing listens there (yet): fail like a refused connect
        setError(QStringLiteral("connect: connected to itself (nothing listening on port %1)").arg(port));
        releaseFd();
        return false;
    }
    return true;
}

bool Socket::listen(const QString& host, quint16 port, int backlog)
{
    if (m_interrupted.load()) {
        setError(QStringLiteral("socket was shut down"));
        return false;
    }
    releaseFd();

    sockaddr_in addr;
    if (!parseHost(host, addr, port)) {
        setError(QStringLiteral("invalid IPv4 host: %1").arg(host));
        return false;
    }
    const Native s = newTcpSocket();
    if (s == kInvalid) {
        setSystemError("socket");
        return false;
    }
    int one = 1;
#ifdef _WIN32
    // Without this another process could bind the same port with SO_REUSEADDR and steal it.
    ::setsockopt(s, SOL_SOCKET, SO_EXCLUSIVEADDRUSE, reinterpret_cast<const char*>(&one), sizeof one);
#else
    ::setsockopt(s, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);  // rebind over TIME_WAIT only
#endif
    m_fd.store(fromNative(s));
    if (m_interrupted.load()) {
        releaseFd();
        setError(QStringLiteral("interrupted"));
        return false;
    }
    if (::bind(s, reinterpret_cast<const sockaddr*>(&addr), sizeof addr) != 0) {
        setSystemError("bind");
        releaseFd();
        return false;
    }
    if (::listen(s, backlog) != 0) {
        setSystemError("listen");
        releaseFd();
        return false;
    }
    return true;
}

std::optional<Socket> Socket::accept(int timeoutMs)
{
    for (;;) {
        const Native s = toNative(m_fd.load());
        if (m_interrupted.load() || s == kInvalid) {
            setError(QLatin1String(m_interrupted.load() ? "interrupted" : "socket not open"));
            return std::nullopt;
        }
        if (timeoutMs >= 0) {
            const int w = waitFor(s, Wait::Read, timeoutMs);
            if (w == 0) {
                setError(QStringLiteral("accept: timed out"));
                return std::nullopt;
            }
            if (m_interrupted.load() || m_fd.load() != fromNative(s)) {  // woken by shutdown()
                setError(QStringLiteral("interrupted"));
                return std::nullopt;
            }
            if (w < 0) {
                setSystemError("accept wait");
                return std::nullopt;
            }
        }
        const Native c = acceptNonInheritable(s);
        if (c == kInvalid) {
            const int e = lastErrno();
            if (interruptedCall(e) && !m_interrupted.load())
                continue;
            setSystemError("accept");
            return std::nullopt;
        }
        if (m_interrupted.load()) {
            closeNative(c);
            setError(QStringLiteral("interrupted"));
            return std::nullopt;
        }
        Socket accepted;
        accepted.m_fd.store(fromNative(c));
        return accepted;
    }
}

int Socket::recvSome(void* buf, int maxLen, int timeoutMs)
{
    if (maxLen <= 0) {
        setError(QStringLiteral("recv: bad length"));
        return -1;
    }
    for (;;) {
        const Native s = toNative(m_fd.load());
        if (m_interrupted.load() || s == kInvalid) {
            setError(QLatin1String(m_interrupted.load() ? "interrupted" : "socket not open"));
            return -1;
        }
        if (timeoutMs >= 0) {
            const int w = waitFor(s, Wait::Read, timeoutMs);
            if (w == 0) {
                setError(QStringLiteral("recv: timed out"));
                return -1;
            }
            if (m_interrupted.load() || m_fd.load() != fromNative(s)) {  // woken by shutdown()
                setError(QStringLiteral("interrupted"));
                return -1;
            }
            if (w < 0) {
                setSystemError("recv wait");
                return -1;
            }
        }
#ifdef _WIN32
        const int n = ::recv(s, static_cast<char*>(buf), maxLen, 0);
#else
        const int n = int(::recv(s, buf, size_t(maxLen), 0));
#endif
        if (m_interrupted.load()) {  // SHUT_RDWR makes a blocked recv return 0: not a real EOF
            setError(QStringLiteral("interrupted"));
            return -1;
        }
        if (n < 0) {
            if (interruptedCall(lastErrno()))
                continue;
            setSystemError("recv");
            return -1;
        }
        return n;
    }
}

bool Socket::recvAll(void* buf, int len, int timeoutMs)
{
    if (len < 0) {
        setError(QStringLiteral("recv: bad length"));
        return false;
    }
    const bool hasDeadline = timeoutMs >= 0;
    const Clock::time_point deadline = Clock::now() + std::chrono::milliseconds(hasDeadline ? timeoutMs : 0);
    auto* p = static_cast<char*>(buf);
    int got = 0;
    while (got < len) {
        const int n = recvSome(p + got, len - got, remainingMs(hasDeadline, deadline));
        if (n == 0) {
            setError(QStringLiteral("connection closed after %1 of %2 bytes").arg(got).arg(len));
            return false;
        }
        if (n < 0)
            return false;  // recvSome set the error
        got += n;
    }
    return true;
}

bool Socket::sendAll(const void* buf, int len)
{
    if (len < 0) {
        setError(QStringLiteral("send: bad length"));
        return false;
    }
    const auto* p = static_cast<const char*>(buf);
    int sent = 0;
    while (sent < len) {
        const Native s = toNative(m_fd.load());
        if (m_interrupted.load() || s == kInvalid) {
            setError(QLatin1String(m_interrupted.load() ? "interrupted" : "socket not open"));
            return false;
        }
#ifdef _WIN32
        const int n = ::send(s, p + sent, len - sent, 0);
#elif defined(MSG_NOSIGNAL)
        const int n = int(::send(s, p + sent, size_t(len - sent), MSG_NOSIGNAL));
#else
        const int n = int(::send(s, p + sent, size_t(len - sent), 0));  // SO_NOSIGPIPE set at creation
#endif
        if (n < 0) {
            if (interruptedCall(lastErrno()) && !m_interrupted.load())
                continue;
            setSystemError("send");
            return false;
        }
        sent += n;
    }
    return true;
}

void Socket::setNoDelay(bool on)
{
    const Native s = toNative(m_fd.load());
    if (s == kInvalid)
        return;
    int value = on ? 1 : 0;
    if (::setsockopt(s, IPPROTO_TCP, TCP_NODELAY, reinterpret_cast<const char*>(&value), sizeof value) != 0)
        setSystemError("setsockopt TCP_NODELAY");
}

void Socket::shutdown()
{
    // Under m_closeMutex so a concurrent close() cannot free the descriptor (and let the OS
    // reuse its number) between our load and the ::shutdown call.
    std::lock_guard lock(m_closeMutex);
    m_interrupted.store(true);
#if SP_INTERRUPT_BY_CLOSE
    releaseFdLocked();
#else
    const Native s = toNative(m_fd.load());
    if (s != kInvalid)
        ::shutdown(s, SHUT_RDWR);
#endif
}

void Socket::close()
{
    releaseFd();
}

bool Socket::isOpen() const
{
    return m_fd.load() != -1 && !m_interrupted.load();
}

QString Socket::lastError() const
{
    std::lock_guard lock(m_errorMutex);
    return m_lastError;
}

int Socket::fd() const
{
    return int(m_fd.load());
}

void Socket::setError(const QString& message) const
{
    std::lock_guard lock(m_errorMutex);
    m_lastError = message;
}

void Socket::setSystemError(const char* what) const
{
    const int code = lastErrno();
    if (m_interrupted.load())
        setError(QStringLiteral("interrupted"));
    else
        setError(QStringLiteral("%1: %2").arg(QLatin1String(what), qt_error_string(code)));
}

void Socket::releaseFd()
{
    std::lock_guard lock(m_closeMutex);
    releaseFdLocked();
}

// Exchange-then-close: whoever wins the exchange closes, so nothing is ever closed twice.
void Socket::releaseFdLocked()
{
    const Native s = toNative(m_fd.exchange(-1));
    if (s == kInvalid)
        return;
#if !SP_INTERRUPT_BY_CLOSE
    ::shutdown(s, SHUT_RDWR);  // Linux: close() alone does not wake a recv blocked in another thread
#endif
    closeNative(s);
}

}  // namespace sp::net
