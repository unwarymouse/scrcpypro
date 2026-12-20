#include "sp/SessionOptions.h"
#include "sp/adb/AdbClient.h"
#include "sp/net/Socket.h"
#include "sp/protocol/Constants.h"
#include "sp/session/ServerDeployer.h"

#include <QDeadlineTimer>
#include <QElapsedTimer>
#include <QFile>
#include <QHostAddress>
#include <QProcess>
#include <QSignalSpy>
#include <QTcpServer>
#include <QTemporaryDir>
#include <QThread>
#include <QtEndian>
#include <QtTest>

#include <algorithm>
#include <memory>
#include <optional>

using namespace sp;

namespace {

const QString kSerial = QStringLiteral("192.168.1.190:5555");
const QString kJar = QStringLiteral("C:/fake/scrcpy-server-v3.3.4");
const QString kFixtureName = QStringLiteral("Pixel 8 Pro");  // first 64 bytes of the fixture

// A loopback port that is free right now (bound by the OS, then released). Windows hands out
// ephemeral ports in sequence: the port returned here is not given to anyone else for a long while,
// but its upper neighbour is the very next one any bind or connect on the machine gets (a parallel
// test run's probe, server or connection). A port that something must bind later is therefore
// always one returned here, never port + 1.
quint16 freePort()
{
    QTcpServer probe;
    if (!probe.listen(QHostAddress::LocalHost, 0))
        return 0;
    return probe.serverPort();
}

// The fake adb's call log, one invocation per line (args joined by spaces).
QStringList readLog(const QString& path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text))
        return {};
    QStringList lines;
    for (const QString& line : QString::fromUtf8(f.readAll()).split(QLatin1Char('\n'), Qt::SkipEmptyParts))
        lines << line.trimmed();
    return lines;
}

int indexOfPrefix(const QStringList& lines, const QString& prefix)
{
    for (int i = 0; i < lines.size(); ++i)
        if (lines[i].startsWith(prefix))
            return i;
    return -1;
}

int countPrefix(const QStringList& lines, const QString& prefix)
{
    int n = 0;
    for (const QString& line : lines)
        n += line.startsWith(prefix) ? 1 : 0;
    return n;
}

// One deployer wired to the fake adb, recording every signal.
struct Harness
{
    std::unique_ptr<AdbClient> adb;
    std::unique_ptr<ServerDeployer> deployer;
    std::optional<ServerSockets> sockets;
    QStringList failures, logs, output;
    QList<int> exits;

    Harness()
        : adb(std::make_unique<AdbClient>(QStringLiteral(TESTS_PYTHON), QStringList{QStringLiteral(TESTS_DIR "/fake_adb.py")}))
        , deployer(std::make_unique<ServerDeployer>(adb.get(), kSerial, kJar))
    {
        QObject::connect(deployer.get(), &ServerDeployer::connected, deployer.get(),
                         [this](ServerSockets& s) { sockets.emplace(std::move(s)); });
        QObject::connect(deployer.get(), &ServerDeployer::failed, deployer.get(),
                         [this](const QString& r) { failures << r; });
        QObject::connect(deployer.get(), &ServerDeployer::log, deployer.get(), [this](const QString& l) { logs << l; });
        QObject::connect(deployer.get(), &ServerDeployer::serverOutput, deployer.get(),
                         [this](const QString& l) { output << l; });
        QObject::connect(deployer.get(), &ServerDeployer::serverExited, deployer.get(), [this](int c) { exits << c; });
    }
    ~Harness()
    {
        sockets.reset();
        deployer.reset();  // stop(); may leave a fire-and-forget "--remove" running in the client
        QDeadlineTimer deadline(5000);
        while (adbBusy() && !deadline.hasExpired())
            QTest::qWait(20);
    }
    bool adbBusy() const
    {
        const QList<QProcess*> procs = adb->findChildren<QProcess*>();
        return std::any_of(procs.begin(), procs.end(), [](QProcess* p) { return p->state() != QProcess::NotRunning; });
    }
    bool processGone() const
    {
        QProcess* p = deployer->serverProcess();
        return !p || p->state() == QProcess::NotRunning;
    }
};

// Two adjacent loopback ports: `first` held by a listener (so the deployer's bind fails there),
// `first + 1` free (a freePort(): the deployer binds it later).
bool occupiedThenFree(net::Socket& holder, quint16& first)
{
    for (int attempt = 0; attempt < 50; ++attempt) {
        const quint16 p = freePort();
        if (p <= 1024)
            continue;
        net::Socket h;
        if (!h.listen(QStringLiteral("127.0.0.1"), quint16(p - 1), 1))
            continue;
        holder = std::move(h);
        first = quint16(p - 1);
        return true;
    }
    return false;
}

QByteArray nameBlock(const QByteArray& name)
{
    QByteArray block(proto::kDeviceNameLen, '\0');
    block.replace(0, name.size(), name);
    return block;
}

} // namespace

class ServerDeployerTest : public QObject
{
    Q_OBJECT

    QTemporaryDir m_dir;
    QString m_log;
    int m_logCounter = 0;

private slots:
    void init()
    {
        QVERIFY(m_dir.isValid());
        m_log = m_dir.filePath(QStringLiteral("adb-%1.log").arg(++m_logCounter));
        qputenv("FAKE_ADB_LOG", m_log.toLocal8Bit());
        qunsetenv("FAKE_SCRCPY_FLAGS");
    }

    void cleanup()
    {
        qunsetenv("FAKE_ADB_FORWARD_BUSY");
        qunsetenv("FAKE_ADB_SCENARIO");
        qunsetenv("FAKE_SCRCPY_PORT");
        qunsetenv("FAKE_ADB_LOG");
    }

    // `adb forward --no-rebind`: a local port adb already forwards (another session's) fails like a busy bind,
    // and the deployer moves on to the next port instead of stealing it.
    void forward_never_rebinds_a_taken_port()
    {
        qputenv("FAKE_ADB_SCENARIO", "noreverse");
        // Nothing binds `busy` (the fake adb only says it is forwarded); the fake server binds busy + 1,
        // so that one is the freePort().
        const quint16 serverPort = freePort();
        QVERIFY(serverPort > 1024);
        const quint16 busy = quint16(serverPort - 1);
        qputenv("FAKE_ADB_FORWARD_BUSY", QByteArray::number(busy));
        qputenv("FAKE_SCRCPY_PORT", QByteArray::number(busy + 1));

        Harness h;
        h.deployer->setPortRange(busy, busy + 1);
        h.deployer->start(SessionOptions{});
        QTRY_VERIFY_WITH_TIMEOUT(h.sockets.has_value() || !h.failures.isEmpty(), 8000);
        QVERIFY2(h.failures.isEmpty(), qPrintable(h.failures.join(QLatin1Char('|'))));
        QCOMPARE(h.sockets->port, int(busy + 1));
        const QStringList calls = readLog(m_log);
        const QString sp = QStringLiteral("-s %1 ").arg(kSerial);
        QVERIFY2(indexOfPrefix(calls, sp + QStringLiteral("forward --no-rebind tcp:%1 ").arg(busy)) >= 0,
                 qPrintable(calls.join(QLatin1Char('|'))));
        QVERIFY(indexOfPrefix(calls, sp + QStringLiteral("forward --no-rebind tcp:%1 ").arg(busy + 1)) >= 0);
        QCOMPARE(indexOfPrefix(calls, sp + QStringLiteral("forward tcp:")), -1);   // never a plain (rebinding) forward

        h.sockets.reset();
        h.deployer->stop();
        QTRY_VERIFY_WITH_TIMEOUT(h.processGone(), 5000);
        QTRY_VERIFY_WITH_TIMEOUT(!h.adbBusy(), 5000);
    }

    void forward_mode_happy_path()
    {
        qputenv("FAKE_ADB_SCENARIO", "noreverse");
        const quint16 port = freePort();
        QVERIFY(port != 0);
        qputenv("FAKE_SCRCPY_PORT", QByteArray::number(port));

        Harness h;
        h.deployer->setPortRange(port, port);
        QVERIFY(h.deployer->serverProcess() == nullptr);
        QElapsedTimer timer;
        timer.start();
        h.deployer->start(SessionOptions{});
        QTRY_VERIFY_WITH_TIMEOUT(h.sockets.has_value() || !h.failures.isEmpty(), 5000);
        QVERIFY2(h.failures.isEmpty(), qPrintable(h.failures.join(QLatin1Char('|'))));
        QVERIFY(timer.elapsed() < 5000);

        ServerSockets& s = *h.sockets;
        QCOMPARE(s.deviceName, kFixtureName);
        QVERIFY(s.forward);
        QCOMPARE(s.port, int(port));
        QVERIFY(s.scid <= 0x7fffffffu);
        QVERIFY(s.video.isOpen());
        QVERIFY(s.control.isOpen());
        // The video socket is positioned right after the device name: codec meta comes next.
        char codec[4];
        QVERIFY(s.video.recvAll(codec, 4, 3000));
        QCOMPARE(qFromBigEndian<quint32>(codec), proto::kCodecH264);

        const QString name = proto::socketName(s.scid);
        const QString sp = QStringLiteral("-s %1 ").arg(kSerial);
        const QStringList calls = readLog(m_log);
        const int push = indexOfPrefix(calls, sp + QStringLiteral("push %1 /data/local/tmp/scrcpy-server.jar").arg(kJar));
        const int reverse = indexOfPrefix(calls, sp + QStringLiteral("reverse localabstract:%1 tcp:%2").arg(name).arg(port));
        const int forward =
            indexOfPrefix(calls, sp + QStringLiteral("forward --no-rebind tcp:%1 localabstract:%2").arg(port).arg(name));
        const int shell = indexOfPrefix(
            calls, sp + QStringLiteral("shell CLASSPATH=/data/local/tmp/scrcpy-server.jar app_process / "
                                       "com.genymobile.scrcpy.Server 3.3.4 scid=%1 log_level=info audio=false")
                            .arg(s.scid, 8, 16, QLatin1Char('0')));
        const int remove = indexOfPrefix(calls, sp + QStringLiteral("forward --remove tcp:%1").arg(port));
        QVERIFY2(push >= 0 && reverse > push && forward > reverse && shell > forward && remove > shell,
                 qPrintable(calls.join(QLatin1Char('|'))));
        QVERIFY(calls[shell].contains(QStringLiteral(" tunnel_forward=true")));
        QVERIFY(!calls[shell].contains(QStringLiteral("control=false")));

        QVERIFY(indexOfPrefix(h.logs, QStringLiteral("$ adb -s %1 push ").arg(kSerial)) >= 0);
        QVERIFY(indexOfPrefix(h.logs, QStringLiteral("$ adb -s %1 shell CLASSPATH=").arg(kSerial)) >= 0);
        QVERIFY(h.output.contains(QStringLiteral("fake_scrcpy_server: listening on %1").arg(port)));

        // Teardown like the session: drop the sockets, then stop(); the server exits on its own.
        QVERIFY(h.deployer->serverProcess() != nullptr);
        h.sockets.reset();
        timer.restart();
        h.deployer->stop();
        QTRY_VERIFY_WITH_TIMEOUT(h.processGone(), 2000);
        QVERIFY(timer.elapsed() < 2000);
        h.deployer->stop();  // idempotent
        QVERIFY(h.failures.isEmpty());
    }

    void reverse_mode_walks_ports_and_accepts_in_order()
    {
        qputenv("FAKE_ADB_SCENARIO", "basic");
        net::Socket holder;
        quint16 first = 0;
        QVERIFY(occupiedThenFree(holder, first));
        const quint16 port = quint16(first + 1);
        const quint16 unusedServerPort = freePort();   // after the pair: never `first`, which is held
        QVERIFY(unusedServerPort != 0 && unusedServerPort != first && unusedServerPort != port);
        qputenv("FAKE_SCRCPY_PORT", QByteArray::number(unusedServerPort));

        Harness h;
        h.deployer->setPortRange(first, port);
        h.deployer->start(SessionOptions{});
        // The server starts after the listener is up (FLOW §5 before §6).
        QTRY_VERIFY_WITH_TIMEOUT(h.deployer->serverProcess() != nullptr || !h.failures.isEmpty(), 5000);
        QVERIFY2(h.failures.isEmpty(), qPrintable(h.failures.join(QLatin1Char('|'))));

        // Like a real device, connect only once the server runs (its fake-adb log line is written).
        QTRY_VERIFY_WITH_TIMEOUT(indexOfPrefix(readLog(m_log), QStringLiteral("-s %1 shell ").arg(kSerial)) >= 0, 5000);

        // Play the device: connect video (send name + marker), then control (send marker).
        net::Socket video, control;
        QVERIFY(video.connect(QStringLiteral("127.0.0.1"), port, 2000));
        const QByteArray videoBytes = nameBlock("Reverse Phone") + QByteArray("VID!");
        QVERIFY(video.sendAll(videoBytes.constData(), int(videoBytes.size())));
        QDeadlineTimer deadline(10000);   // generous: the listener can be slow to accept again under load
        bool controlUp = false;
        while (!controlUp && !deadline.hasExpired()) {
            controlUp = control.connect(QStringLiteral("127.0.0.1"), port, 500);
            if (!controlUp)
                QThread::msleep(50);
        }
        QVERIFY(controlUp);
        QVERIFY(control.sendAll("CTL!", 4));

        QTRY_VERIFY_WITH_TIMEOUT(h.sockets.has_value() || !h.failures.isEmpty(), 5000);
        QVERIFY2(h.failures.isEmpty(), qPrintable(h.failures.join(QLatin1Char('|'))));
        ServerSockets& s = *h.sockets;
        QCOMPARE(s.deviceName, QStringLiteral("Reverse Phone"));
        QVERIFY(!s.forward);
        QCOMPARE(s.port, int(port));
        char marker[4];
        QVERIFY(s.video.recvAll(marker, 4, 2000));
        QCOMPARE(QByteArray(marker, 4), QByteArray("VID!"));
        QVERIFY(s.control.recvAll(marker, 4, 2000));
        QCOMPARE(QByteArray(marker, 4), QByteArray("CTL!"));

        const QString name = proto::socketName(s.scid);
        const QString sp = QStringLiteral("-s %1 ").arg(kSerial);
        const QStringList calls = readLog(m_log);
        const int rev1 = indexOfPrefix(calls, sp + QStringLiteral("reverse localabstract:%1 tcp:%2").arg(name).arg(first));
        const int rev2 = indexOfPrefix(calls, sp + QStringLiteral("reverse localabstract:%1 tcp:%2").arg(name).arg(port));
        const int shell = indexOfPrefix(calls, sp + QStringLiteral("shell CLASSPATH="));
        const QString removeCmd = sp + QStringLiteral("reverse --remove localabstract:%1").arg(name);
        const int remove1 = indexOfPrefix(calls, removeCmd);
        QVERIFY2(rev1 >= 0 && remove1 > rev1 && rev2 > remove1 && shell > rev2, qPrintable(calls.join(QLatin1Char('|'))));
        QCOMPARE(countPrefix(calls, removeCmd), 2);  // the bind failure, then the tunnel after connecting
        QVERIFY(calls.lastIndexOf(removeCmd) > shell);
        QCOMPARE(countPrefix(calls, sp + QStringLiteral("forward")), 0);
        QVERIFY(!calls[shell].contains(QStringLiteral("tunnel_forward")));

        h.sockets.reset();
        h.deployer->stop();
        QTRY_VERIFY_WITH_TIMEOUT(h.processGone(), 2000);
    }

    void push_failure_fails()
    {
        qputenv("FAKE_ADB_SCENARIO", "pushfail");
        Harness h;
        h.deployer->start(SessionOptions{});
        QTRY_VERIFY_WITH_TIMEOUT(!h.failures.isEmpty(), 5000);
        QCOMPARE(h.failures.size(), 1);
        QVERIFY2(h.failures.first().contains(QStringLiteral("push")), qPrintable(h.failures.first()));
        QVERIFY2(h.failures.first().contains(QStringLiteral("failed to copy")), qPrintable(h.failures.first()));
        QVERIFY(!h.sockets.has_value());
        QVERIFY(h.deployer->serverProcess() == nullptr);
        const QStringList calls = readLog(m_log);
        QCOMPARE(calls.size(), 1);  // nothing after the push
        h.deployer->stop();
        QCOMPARE(h.failures.size(), 1);
    }

    void server_dies_before_connect()
    {
        qputenv("FAKE_ADB_SCENARIO", "servercrash");
        const quint16 port = freePort();
        QVERIFY(port != 0);
        Harness h;
        h.deployer->setPortRange(port, port);
        QElapsedTimer timer;
        timer.start();
        h.deployer->start(SessionOptions{});
        QTRY_VERIFY_WITH_TIMEOUT(!h.failures.isEmpty(), 12000);
        QVERIFY(timer.elapsed() < 12000);
        QCOMPARE(h.failures.size(), 1);
        QVERIFY2(h.failures.first().contains(QStringLiteral("[server] ERROR: boom")), qPrintable(h.failures.first()));
        QVERIFY(h.output.contains(QStringLiteral("[server] ERROR: boom")));
        QVERIFY(!h.sockets.has_value());
        QVERIFY(h.exits.isEmpty());  // serverExited is for after connected()
        // The reverse tunnel registered for this attempt is removed on the failure path.
        QTRY_VERIFY_WITH_TIMEOUT(
            countPrefix(readLog(m_log), QStringLiteral("-s %1 reverse --remove localabstract:scrcpy_").arg(kSerial)) == 1, 3000);
        QVERIFY(h.processGone());
    }

    void view_only_skips_control()
    {
        qputenv("FAKE_ADB_SCENARIO", "noreverse");
        const quint16 port = freePort();
        QVERIFY(port != 0);
        qputenv("FAKE_SCRCPY_PORT", QByteArray::number(port));
        Harness h;
        h.deployer->setPortRange(port, port);
        SessionOptions options;
        options.viewOnly = true;
        h.deployer->start(options);
        QTRY_VERIFY_WITH_TIMEOUT(h.sockets.has_value() || !h.failures.isEmpty(), 5000);
        QVERIFY2(h.failures.isEmpty(), qPrintable(h.failures.join(QLatin1Char('|'))));
        ServerSockets& s = *h.sockets;
        QCOMPARE(s.deviceName, kFixtureName);
        QVERIFY(s.video.isOpen());
        QVERIFY(!s.control.isOpen());
        const QStringList calls = readLog(m_log);
        const int shell = indexOfPrefix(calls, QStringLiteral("-s %1 shell CLASSPATH=").arg(kSerial));
        QVERIFY(shell >= 0);
        QVERIFY(calls[shell].contains(QStringLiteral(" control=false")));
        h.sockets.reset();
        h.deployer->stop();
        QTRY_VERIFY_WITH_TIMEOUT(h.processGone(), 2000);
    }

    void server_exit_after_connected_emits_serverExited()
    {
        qputenv("FAKE_ADB_SCENARIO", "noreverse");
        const quint16 port = freePort();
        QVERIFY(port != 0);
        qputenv("FAKE_SCRCPY_PORT", QByteArray::number(port));
        qputenv("FAKE_SCRCPY_FLAGS", "--rate 1 --exit-after 4");  // dies ~2 s after connecting
        Harness h;
        h.deployer->setPortRange(port, port);
        h.deployer->start(SessionOptions{});
        QTRY_VERIFY_WITH_TIMEOUT(h.sockets.has_value() || !h.failures.isEmpty(), 5000);
        QVERIFY2(h.failures.isEmpty(), qPrintable(h.failures.join(QLatin1Char('|'))));
        QTRY_COMPARE_WITH_TIMEOUT(h.exits.size(), 1, 6000);
        QCOMPARE(h.exits.first(), 0);
        QVERIFY(h.failures.isEmpty());

        // The session is over: start() works again without an explicit stop().
        h.sockets.reset();
        h.deployer->start(SessionOptions{});
        QTRY_VERIFY_WITH_TIMEOUT(h.sockets.has_value() || !h.failures.isEmpty(), 5000);
        QVERIFY2(h.failures.isEmpty(), qPrintable(h.failures.join(QLatin1Char('|'))));
        QCOMPARE(h.sockets->deviceName, kFixtureName);
        QTRY_COMPARE_WITH_TIMEOUT(h.exits.size(), 2, 6000);
    }

    void stop_before_connected_cleans_up()
    {
        qputenv("FAKE_ADB_SCENARIO", "basic");  // reverse mode: the worker blocks in accept()
        const quint16 port = freePort();
        QVERIFY(port > 1024 && port < 65535);
        // The fake server needs a port of its own, never the tunnel port, and not port + 1 (see
        // freePort()): taken there by something else, it made the fake server exit at once.
        quint16 serverPort = freePort();
        for (int i = 0; i < 10 && serverPort == port; ++i)
            serverPort = freePort();
        QVERIFY(serverPort != 0 && serverPort != port);
        qputenv("FAKE_SCRCPY_PORT", QByteArray::number(serverPort));
        Harness h;
        h.deployer->stop();  // before start: no-op
        h.deployer->setPortRange(port, port);
        h.deployer->start(SessionOptions{});
        QTRY_VERIFY_WITH_TIMEOUT(h.deployer->serverProcess() != nullptr || !h.failures.isEmpty(), 5000);
        QVERIFY2(h.failures.isEmpty(), qPrintable(h.failures.join(QLatin1Char('|'))));
        QTRY_VERIFY_WITH_TIMEOUT(!h.output.isEmpty(), 5000);  // the fake server is up and waiting
        QVERIFY2(h.failures.isEmpty(), qPrintable(h.failures.join(QLatin1Char('|')) + QLatin1Char('|') + h.output.join(QLatin1Char('|'))));

        QElapsedTimer timer;
        timer.start();
        h.deployer->stop();
        QVERIFY2(timer.elapsed() < 2500, qPrintable(QString::number(timer.elapsed())));
        QVERIFY(h.processGone());
        h.deployer->stop();  // idempotent
        QTRY_VERIFY_WITH_TIMEOUT(
            countPrefix(readLog(m_log), QStringLiteral("-s %1 reverse --remove localabstract:scrcpy_").arg(kSerial)) == 1, 3000);
        QTest::qWait(300);  // nothing may arrive after stop()
        QVERIFY2(h.failures.isEmpty(), qPrintable(h.failures.join(QLatin1Char('|'))));
        QVERIFY(!h.sockets.has_value());
        QVERIFY(h.exits.isEmpty());

        // The listener is gone: the port can be bound again.
        net::Socket rebind;
        QVERIFY(rebind.listen(QStringLiteral("127.0.0.1"), port, 1));
    }

    // stop() (or destruction) while `adb reverse`/`adb forward` is still running: when the
    // command later succeeds, its tunnel is removed again and nothing else happens.
    void stop_while_tunnel_command_in_flight_undoes_it()
    {
        for (const bool destroy : {false, true}) {
            QFile::remove(m_log);
            qputenv("FAKE_ADB_SCENARIO", "slowtunnel");
            const quint16 port = freePort();
            QVERIFY(port != 0);
            Harness h;
            h.deployer->setPortRange(port, port);
            h.deployer->start(SessionOptions{});
            const QString reverse = QStringLiteral("-s %1 reverse localabstract:scrcpy_").arg(kSerial);
            QTRY_VERIFY_WITH_TIMEOUT(indexOfPrefix(readLog(m_log), reverse) >= 0, 5000);  // started, sleeping 1 s
            if (destroy)
                h.deployer.reset();
            else
                h.deployer->stop();
            const QString remove = QStringLiteral("-s %1 reverse --remove localabstract:scrcpy_").arg(kSerial);
            QTRY_VERIFY_WITH_TIMEOUT(countPrefix(readLog(m_log), remove) == 1, 5000);
            QTest::qWait(300);
            const QStringList calls = readLog(m_log);
            QVERIFY2(indexOfPrefix(calls, remove) > indexOfPrefix(calls, reverse), qPrintable(calls.join(QLatin1Char('|'))));
            QCOMPARE(countPrefix(calls, QStringLiteral("-s %1 shell").arg(kSerial)), 0);
            QCOMPARE(countPrefix(calls, QStringLiteral("-s %1 forward").arg(kSerial)), 0);
            QVERIFY(h.failures.isEmpty());
            QVERIFY(!h.sockets.has_value());
            if (!destroy)
                QVERIFY(h.deployer->serverProcess() == nullptr);
        }
    }

    void missing_adb_client_fails_asynchronously()
    {
        ServerDeployer deployer(nullptr, kSerial, kJar);
        QSignalSpy failed(&deployer, &ServerDeployer::failed);
        deployer.start(SessionOptions{});
        QCOMPARE(failed.count(), 0);  // never inside start()
        QTRY_COMPARE_WITH_TIMEOUT(failed.count(), 1, 2000);
        QVERIFY(failed.first().first().toString().contains(QStringLiteral("adb")));
    }
};

QTEST_GUILESS_MAIN(ServerDeployerTest)
#include "server_deployer_test.moc"
