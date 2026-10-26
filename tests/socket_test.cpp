#include "sp/net/Socket.h"

#include <QElapsedTimer>
#include <QFuture>
#include <QHostAddress>
#include <QProcess>
#include <QScopeGuard>
#include <QTcpServer>
#include <QTcpSocket>
#include <QThread>
#include <QtConcurrent/QtConcurrentRun>
#include <QtTest>

#include <atomic>
#include <cstring>
#include <memory>
#include <optional>

#ifdef Q_OS_WIN
#include <qt_windows.h>
#else
#include <fcntl.h>
#endif

using sp::net::Socket;

namespace {

// A loopback port that is free right now (bound by the OS, then released).
quint16 freePort()
{
    QTcpServer probe;
    if (!probe.listen(QHostAddress::LocalHost, 0))
        return 0;
    return probe.serverPort();
}

template <typename T>
bool waitFinished(const QFuture<T>& future, int timeoutMs)
{
    QElapsedTimer timer;
    timer.start();
    while (!future.isFinished()) {
        if (timer.elapsed() > timeoutMs)
            return false;
        QThread::msleep(5);
    }
    return true;
}

// True when a child process would inherit this native descriptor.
bool inheritable(int fd)
{
#ifdef Q_OS_WIN
    DWORD flags = 0;
    if (!::GetHandleInformation(reinterpret_cast<HANDLE>(qintptr(fd)), &flags))
        return true;   // unknown: treat as the unsafe answer
    return (flags & HANDLE_FLAG_INHERIT) != 0;
#else
    const int flags = ::fcntl(fd, F_GETFD);
    return flags == -1 || (flags & FD_CLOEXEC) == 0;
#endif
}

// A QTcpServer peer plus a connected sp::net::Socket client.
struct Pair
{
    QTcpServer server;
    Socket client;
    std::unique_ptr<QTcpSocket> peer;

    bool open()
    {
        if (!server.listen(QHostAddress::LocalHost, 0))
            return false;
        if (!client.connect(QStringLiteral("127.0.0.1"), server.serverPort(), 2000))
            return false;
        if (!server.waitForNewConnection(2000))
            return false;
        peer.reset(server.nextPendingConnection());
        if (!peer)
            return false;
        peer->setParent(nullptr);
        return true;
    }

    // Unblocks any worker still stuck in a client call (failure paths), so the
    // thread pool can drain instead of hanging the test executable.
    void teardown()
    {
        client.shutdown();
        client.close();
        if (peer) {
            peer->abort();
            peer.reset();
        }
        server.close();
    }
};

// Keeps the raw accepted descriptor instead of wrapping it in a QTcpSocket.
class RawServer : public QTcpServer
{
public:
    qintptr descriptor = -1;

protected:
    void incomingConnection(qintptr socketDescriptor) override { descriptor = socketDescriptor; }
};

}  // namespace

class SocketTest : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase() { QVERIFY(Socket::initialize()); }

    void initialize_is_idempotent()
    {
        QVERIFY(Socket::initialize());
        QVERIFY(Socket::initialize());
    }

    void connect_send_recv()
    {
        Pair p;
        auto guard = qScopeGuard([&] { p.teardown(); });
        QVERIFY(p.open());
        QVERIFY(p.client.isOpen());
        p.client.setNoDelay(true);

        QVERIFY(p.client.sendAll("hello", 5));
        QByteArray got;
        while (got.size() < 5 && p.peer->waitForReadyRead(2000))
            got += p.peer->readAll();
        QCOMPARE(got, QByteArray("hello"));

        p.peer->write(got);  // echo
        QVERIFY(p.peer->waitForBytesWritten(2000));
        char buf[5] = {};
        QVERIFY(p.client.recvAll(buf, 5, 2000));
        QCOMPARE(QByteArray(buf, 5), QByteArray("hello"));
    }

    void connect_localhost_name()
    {
        QTcpServer server;
        QVERIFY(server.listen(QHostAddress::LocalHost, 0));
        Socket s;
        QVERIFY(s.connect(QStringLiteral("localhost"), server.serverPort(), 2000));
        QVERIFY(server.waitForNewConnection(2000));
        delete server.nextPendingConnection();
    }

    void connect_refused_fast()
    {
        const quint16 port = freePort();
        QVERIFY(port != 0);
        Socket s;
        QElapsedTimer timer;
        timer.start();
        QVERIFY(!s.connect(QStringLiteral("127.0.0.1"), port, 3000));
        QVERIFY2(timer.elapsed() < 1000, qPrintable(QString::number(timer.elapsed())));
        QVERIFY(!s.isOpen());
        QVERIFY(!s.lastError().isEmpty());
    }

    void connect_bad_host_fails()
    {
        Socket s;
        QVERIFY(!s.connect(QStringLiteral("not.an.ip"), 1234, 500));
        QVERIFY(!s.lastError().isEmpty());
    }

    void recv_all_waits_for_split_writes()
    {
        Pair p;
        auto guard = qScopeGuard([&] { p.teardown(); });
        QVERIFY(p.open());

        char buf[4] = {};
        QFuture<bool> f = QtConcurrent::run([&] { return p.client.recvAll(buf, 4, 5000); });
        auto waitGuard = qScopeGuard([&] { p.client.shutdown(); f.waitForFinished(); p.teardown(); });

        p.peer->write("ab");
        QVERIFY(p.peer->waitForBytesWritten(2000));
        QThread::msleep(150);
        QVERIFY2(!f.isFinished(), "recvAll returned after only 2 of 4 bytes");

        p.peer->write("cd");
        QVERIFY(p.peer->waitForBytesWritten(2000));
        QVERIFY(waitFinished(f, 2000));
        QVERIFY(f.result());
        QCOMPARE(QByteArray(buf, 4), QByteArray("abcd"));
    }

    void recv_some_partial_eof_and_timeout()
    {
        Pair p;
        auto guard = qScopeGuard([&] { p.teardown(); });
        QVERIFY(p.open());

        char buf[16] = {};
        QElapsedTimer timer;
        timer.start();
        QCOMPARE(p.client.recvSome(buf, sizeof buf, 200), -1);  // nothing sent: timeout
        QVERIFY(timer.elapsed() >= 150);
        QVERIFY(p.client.isOpen());

        p.peer->write("xyz");
        QVERIFY(p.peer->waitForBytesWritten(2000));
        QCOMPARE(p.client.recvSome(buf, sizeof buf, 2000), 3);
        QCOMPARE(QByteArray(buf, 3), QByteArray("xyz"));

        p.peer->disconnectFromHost();
        QCOMPARE(p.client.recvSome(buf, sizeof buf, 2000), 0);  // orderly EOF
    }

    void recv_all_timeout_and_eof()
    {
        Pair p;
        auto guard = qScopeGuard([&] { p.teardown(); });
        QVERIFY(p.open());

        char buf[4] = {};
        QElapsedTimer timer;
        timer.start();
        QVERIFY(!p.client.recvAll(buf, 4, 200));
        QVERIFY(timer.elapsed() >= 150 && timer.elapsed() < 1500);

        p.peer->write("ab");
        QVERIFY(p.peer->waitForBytesWritten(2000));
        p.peer->disconnectFromHost();
        QVERIFY(!p.client.recvAll(buf, 4, 2000));  // EOF after 2 of 4 bytes
    }

    void shutdown_from_other_thread_unblocks_recv()
    {
        Pair p;
        auto guard = qScopeGuard([&] { p.teardown(); });
        QVERIFY(p.open());

        char buf[4] = {};
        QFuture<bool> f = QtConcurrent::run([&] { return p.client.recvAll(buf, 4); });
        auto waitGuard = qScopeGuard([&] { p.client.shutdown(); f.waitForFinished(); p.teardown(); });
        QThread::msleep(200);
        QVERIFY2(!f.isFinished(), "recvAll did not block");

        QElapsedTimer timer;
        timer.start();
        p.client.shutdown();
        QVERIFY2(waitFinished(f, 1000), "shutdown() did not wake the blocked recvAll");
        QVERIFY(!f.result());
        QVERIFY(timer.elapsed() < 1000);
        QVERIFY(!p.client.isOpen());
    }

    void shutdown_from_other_thread_unblocks_timed_recv()
    {
        Pair p;
        auto guard = qScopeGuard([&] { p.teardown(); });
        QVERIFY(p.open());

        char buf[4] = {};
        QFuture<int> f = QtConcurrent::run([&] { return p.client.recvSome(buf, 4, 10000); });
        auto waitGuard = qScopeGuard([&] { p.client.shutdown(); f.waitForFinished(); p.teardown(); });
        QThread::msleep(200);
        QVERIFY(!f.isFinished());
        p.client.shutdown();
        QVERIFY2(waitFinished(f, 1000), "shutdown() did not wake a recv waiting with a timeout");
        QCOMPARE(f.result(), -1);
    }

    void shutdown_from_other_thread_unblocks_accept()
    {
        const quint16 port = freePort();
        QVERIFY(port != 0);
        Socket listener;
        auto guard = qScopeGuard([&] { listener.shutdown(); listener.close(); });
        QVERIFY(listener.listen(QStringLiteral("127.0.0.1"), port, 4));

        QFuture<bool> f = QtConcurrent::run([&] { return listener.accept(-1).has_value(); });
        auto waitGuard = qScopeGuard([&] { listener.shutdown(); f.waitForFinished(); listener.close(); });
        QThread::msleep(200);
        QVERIFY(!f.isFinished());
        listener.shutdown();
        QVERIFY2(waitFinished(f, 1000), "shutdown() did not wake the blocked accept");
        QVERIFY(!f.result());
    }

    void shutdown_from_other_thread_unblocks_timed_accept()
    {
        const quint16 port = freePort();
        QVERIFY(port != 0);
        Socket listener;
        auto guard = qScopeGuard([&] { listener.shutdown(); listener.close(); });
        QVERIFY(listener.listen(QStringLiteral("127.0.0.1"), port, 4));

        QFuture<bool> f = QtConcurrent::run([&] { return listener.accept(5000).has_value(); });
        auto waitGuard = qScopeGuard([&] { listener.shutdown(); f.waitForFinished(); listener.close(); });
        QThread::msleep(200);
        QVERIFY(!f.isFinished());
        listener.shutdown();
        QVERIFY2(waitFinished(f, 1000), "shutdown() did not wake an accept waiting with a timeout");
        QVERIFY(!f.result());
    }

    // A child process started while our sockets are open must not inherit them (QProcess on
    // Windows passes bInheritHandles=TRUE): an inherited handle keeps the socket alive in the
    // child, so close() would not reach the peer and shutdown() would not wake accept().
    void sockets_are_not_inherited_by_child_processes()
    {
        const quint16 port = freePort();
        QVERIFY(port != 0);
        Socket listener;
        auto guard = qScopeGuard([&] { listener.shutdown(); listener.close(); });
        QVERIFY(listener.listen(QStringLiteral("127.0.0.1"), port, 4));
        Socket client;
        QVERIFY(client.connect(QStringLiteral("127.0.0.1"), port, 2000));
        std::optional<Socket> accepted = listener.accept(2000);
        QVERIFY(accepted.has_value());

        QProcess child;
        child.start(QStringLiteral(TESTS_PYTHON), {QStringLiteral("-c"), QStringLiteral("import time; time.sleep(10)")});
        QVERIFY(child.waitForStarted(5000));
        auto childGuard = qScopeGuard([&] {
            child.kill();
            child.waitForFinished(3000);
        });

        // Closing our end must reach the peer (EOF) while the child is alive.
        client.close();
        char byte = 0;
        QElapsedTimer timer;
        timer.start();
        QCOMPARE(accepted->recvSome(&byte, 1, 2000), 0);
        QVERIFY2(timer.elapsed() < 1000, qPrintable(QString::number(timer.elapsed())));

        // shutdown() must wake an accept() waiting with a timeout while the child is alive.
        QFuture<bool> f = QtConcurrent::run([&] { return listener.accept(5000).has_value(); });
        auto waitGuard = qScopeGuard([&] { listener.shutdown(); f.waitForFinished(); });
        QThread::msleep(200);
        QVERIFY(!f.isFinished());
        listener.shutdown();
        QVERIFY2(waitFinished(f, 1000), "shutdown() did not wake the accept while a child process runs");
        QVERIFY(!f.result());
    }

    // Every path that produces a descriptor marks it non-inheritable: listen, connect, accept (the
    // accept branch) and fromFd (adopted descriptors).
    void every_descriptor_is_non_inheritable()
    {
        const quint16 port = freePort();
        QVERIFY(port != 0);
        Socket listener;
        auto guard = qScopeGuard([&] { listener.shutdown(); listener.close(); });
        QVERIFY(listener.listen(QStringLiteral("127.0.0.1"), port, 4));
        QVERIFY(!inheritable(listener.fd()));
        Socket client;
        QVERIFY(client.connect(QStringLiteral("127.0.0.1"), port, 2000));
        QVERIFY(!inheritable(client.fd()));
        std::optional<Socket> accepted = listener.accept(2000);
        QVERIFY(accepted.has_value());
        QVERIFY(!inheritable(accepted->fd()));

        // Qt's own descriptors are inheritable on POSIX (no CLOEXEC on accept) and may be on Windows;
        // make one inheritable explicitly so the test proves fromFd clears it.
        RawServer server;
        QVERIFY(server.listen(QHostAddress::LocalHost, 0));
        QTcpSocket peer;
        peer.connectToHost(QHostAddress::LocalHost, server.serverPort());
        QVERIFY(peer.waitForConnected(2000));
        QVERIFY(server.waitForNewConnection(2000));
        const int raw = int(server.descriptor);
#ifdef Q_OS_WIN
        QVERIFY(::SetHandleInformation(reinterpret_cast<HANDLE>(qintptr(raw)), HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT));
#else
        QVERIFY(::fcntl(raw, F_SETFD, ::fcntl(raw, F_GETFD) & ~FD_CLOEXEC) == 0);
#endif
        QVERIFY(inheritable(raw));
        Socket adopted = Socket::fromFd(raw);
        QVERIFY(adopted.isOpen());
        QVERIFY(!inheritable(adopted.fd()));
        peer.abort();
    }

    // The controller pattern: one thread only recvSome()s, another only sendAll()s, on one socket.
    void concurrent_recv_and_send_then_shutdown_wakes_both()
    {
        Pair p;
        auto guard = qScopeGuard([&] { p.teardown(); });
        QVERIFY(p.open());

        std::atomic<bool> recvOk{true};
        QFuture<qint64> receiver = QtConcurrent::run([&] {
            qint64 total = 0;
            char buf[256];
            for (;;) {
                const int n = p.client.recvSome(buf, sizeof buf);
                if (n <= 0)
                    return total;
                for (int i = 0; i < n; ++i)  // echo preserves order: byte k is '0' + k % 10
                    if (buf[i] != char('0' + (total + i) % 10))
                        recvOk = false;
                total += n;
            }
        });
        QFuture<qint64> sender = QtConcurrent::run([&] {
            qint64 total = 0;
            while (p.client.sendAll("0123456789", 10)) {
                total += 10;
                QThread::msleep(2);
            }
            return total;
        });
        auto waitGuard = qScopeGuard([&] {
            p.client.shutdown();
            receiver.waitForFinished();
            sender.waitForFinished();
            p.teardown();
        });

        QElapsedTimer echoTimer;  // peer echoes on the test thread
        echoTimer.start();
        while (echoTimer.elapsed() < 400) {
            if (p.peer->waitForReadyRead(20)) {
                p.peer->write(p.peer->readAll());
                p.peer->waitForBytesWritten(1000);
            }
        }
        QVERIFY(!receiver.isFinished());
        QVERIFY(!sender.isFinished());

        QElapsedTimer timer;
        timer.start();
        p.client.shutdown();
        QVERIFY2(waitFinished(receiver, 1000), "shutdown() did not wake the recvSome loop");
        QVERIFY2(waitFinished(sender, 1000), "shutdown() did not stop the sendAll loop");
        QVERIFY(timer.elapsed() < 1000);
        QVERIFY(receiver.result() > 0);
        QVERIFY(sender.result() > 0);
        QVERIFY(recvOk.load());
    }

    void shutdown_from_other_thread_unblocks_timed_connect()
    {
        Socket s;
        // Non-routable address: the SYN goes unanswered, so connect waits for its 5 s timeout.
        QFuture<bool> f =
            QtConcurrent::run([&] { return s.connect(QStringLiteral("10.255.255.1"), 9, 5000); });
        auto waitGuard = qScopeGuard([&] { s.shutdown(); f.waitForFinished(); });
        QThread::msleep(200);
        if (f.isFinished())
            QSKIP("10.255.255.1 fails fast on this network; cannot hold a connect in progress");

        QElapsedTimer timer;
        timer.start();
        s.shutdown();
        QVERIFY2(waitFinished(f, 1000), "shutdown() did not wake the timed connect");
        QVERIFY(!f.result());
        QVERIFY(timer.elapsed() < 1000);
        QVERIFY(!s.isOpen());
    }

    void negative_lengths_fail()
    {
        Pair p;
        auto guard = qScopeGuard([&] { p.teardown(); });
        QVERIFY(p.open());
        char buf[4] = {};
        QVERIFY(!p.client.recvAll(buf, -1, 100));
        QVERIFY(!p.client.sendAll(buf, -1));
        QVERIFY(p.client.recvAll(buf, 0, 100));  // zero bytes is trivially complete
        QVERIFY(p.client.sendAll(buf, 0));
    }

    void shutdown_is_sticky_close_is_not()
    {
        QTcpServer server;
        QVERIFY(server.listen(QHostAddress::LocalHost, 0));

        Socket a;
        QVERIFY(a.connect(QStringLiteral("127.0.0.1"), server.serverPort(), 2000));
        a.close();
        QVERIFY(!a.isOpen());
        QVERIFY(a.connect(QStringLiteral("127.0.0.1"), server.serverPort(), 2000));  // reusable
        QVERIFY(a.isOpen());

        Socket b;
        b.shutdown();
        QVERIFY(!b.connect(QStringLiteral("127.0.0.1"), server.serverPort(), 2000));  // spent
        QVERIFY(!b.isOpen());

        while (server.waitForNewConnection(200))
            delete server.nextPendingConnection();
    }

    void listen_accept_timeout()
    {
        const quint16 port = freePort();
        QVERIFY(port != 0);
        Socket listener;
        QVERIFY(listener.listen(QStringLiteral("127.0.0.1"), port, 4));
        QElapsedTimer timer;
        timer.start();
        QVERIFY(!listener.accept(300).has_value());
        QVERIFY2(timer.elapsed() >= 250 && timer.elapsed() < 1500,
                 qPrintable(QString::number(timer.elapsed())));
        QVERIFY(listener.isOpen());
    }

    void listen_accept_ok()
    {
        const quint16 port = freePort();
        QVERIFY(port != 0);
        Socket listener;
        QVERIFY(listener.listen(QStringLiteral("localhost"), port, 4));

        QTcpSocket peer;
        peer.connectToHost(QHostAddress::LocalHost, port);
        std::optional<Socket> conn = listener.accept(2000);
        QVERIFY(conn.has_value());
        QVERIFY(conn->isOpen());
        QVERIFY(peer.waitForConnected(2000));

        QVERIFY(conn->sendAll("ping", 4));
        QByteArray got;
        while (got.size() < 4 && peer.waitForReadyRead(2000))
            got += peer.readAll();
        QCOMPARE(got, QByteArray("ping"));

        peer.write("pong");
        QVERIFY(peer.waitForBytesWritten(2000));
        char buf[4] = {};
        QVERIFY(conn->recvAll(buf, 4, 2000));
        QCOMPARE(QByteArray(buf, 4), QByteArray("pong"));
        peer.abort();
    }

    void listen_port_in_use_fails()
    {
        QTcpServer holder;
        QVERIFY(holder.listen(QHostAddress::LocalHost, 0));
        Socket s;
        QVERIFY(!s.listen(QStringLiteral("127.0.0.1"), holder.serverPort(), 4));
        QVERIFY(!s.isOpen());
        QVERIFY(!s.lastError().isEmpty());
    }

    void move_transfers_ownership()
    {
        Pair p;
        auto guard = qScopeGuard([&] { p.teardown(); });
        QVERIFY(p.open());

        const int fd = p.client.fd();
        QVERIFY(fd != -1);
        Socket moved(std::move(p.client));
        QCOMPARE(moved.fd(), fd);
        QCOMPARE(p.client.fd(), -1);
        QVERIFY(!p.client.isOpen());

        Socket assigned;
        assigned = std::move(moved);
        QCOMPARE(assigned.fd(), fd);
        QCOMPARE(moved.fd(), -1);
        QVERIFY(assigned.sendAll("m", 1));
        QVERIFY(p.peer->waitForReadyRead(2000));
        QCOMPARE(p.peer->readAll(), QByteArray("m"));
    }

    void from_fd_adopts_descriptor_in_blocking_mode()
    {
        QVERIFY(!Socket::fromFd(-1).isOpen());

        // Qt hands us the raw accepted descriptor (non-blocking, like its listener) and does not own it.
        RawServer server;
        QVERIFY(server.listen(QHostAddress::LocalHost, 0));
        QTcpSocket peer;
        peer.connectToHost(QHostAddress::LocalHost, server.serverPort());
        QVERIFY(peer.waitForConnected(2000));
        QVERIFY(server.waitForNewConnection(2000));
        QVERIFY(server.descriptor != -1);

        Socket adopted = Socket::fromFd(int(server.descriptor));
        QVERIFY(adopted.isOpen());
        QCOMPARE(adopted.fd(), int(server.descriptor));

        // Blocking mode: a timeout-less recvAll waits for the late write instead of failing.
        char buf[2] = {};
        QFuture<bool> f = QtConcurrent::run([&] { return adopted.recvAll(buf, 2); });
        auto waitGuard = qScopeGuard([&] { adopted.shutdown(); f.waitForFinished(); });
        QThread::msleep(100);
        QVERIFY(!f.isFinished());
        peer.write("ok");
        QVERIFY(peer.waitForBytesWritten(2000));
        if (!waitFinished(f, 2000)) {
            adopted.shutdown();
            waitFinished(f, 2000);
            QFAIL("recvAll on adopted descriptor did not complete");
        }
        QVERIFY(f.result());
        QCOMPARE(QByteArray(buf, 2), QByteArray("ok"));
        peer.abort();
    }
};

QTEST_MAIN(SocketTest)
#include "socket_test.moc"
