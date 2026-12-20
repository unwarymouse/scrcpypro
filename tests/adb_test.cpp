#include "sp/adb/AdbClient.h"
#include "sp/adb/AdbParse.h"

#include <QElapsedTimer>
#include <QEventLoop>
#include <QFile>
#include <QProcess>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QThread>
#include <QTimer>
#include <QtTest>

#include <memory>

namespace {

QString fakeAdbPath()
{
    return QStringLiteral(TESTS_DIR "/fake_adb.py");
}

sp::AdbClient* makeFake(QObject* parent = nullptr)
{
    return new sp::AdbClient(QStringLiteral(TESTS_PYTHON), {fakeAdbPath()}, parent);
}

const char* const kDevicesL =
    "List of devices attached\n"
    "192.168.1.190:5555      device product:husky model:Pixel_8_Pro device:husky transport_id:3\n"
    "2B141FDH2004G3     unauthorized\n"
    "\n";

} // namespace

class AdbTest : public QObject
{
    Q_OBJECT

private slots:
    void cleanup()
    {
        qunsetenv("FAKE_ADB_SCENARIO");
        qunsetenv("FAKE_ADB_LOG");
    }

    // ---- parsers -------------------------------------------------------------------------

    void devices_l_parse()
    {
        const auto list = sp::adbparse::parseDevicesL(QString::fromLatin1(kDevicesL));
        QCOMPARE(list.size(), 2);
        QCOMPARE(list[0].serial, QStringLiteral("192.168.1.190:5555"));
        QCOMPARE(list[0].state, QStringLiteral("device"));
        QVERIFY(list[0].isWireless());
        QVERIFY(list[0].isOnline());
        QCOMPARE(list[0].product, QStringLiteral("husky"));
        QCOMPARE(list[0].model, QStringLiteral("Pixel_8_Pro"));
        QCOMPARE(list[0].device, QStringLiteral("husky"));
        QCOMPARE(list[0].transportId, QStringLiteral("3"));
        QCOMPARE(list[1].serial, QStringLiteral("2B141FDH2004G3"));
        QCOMPARE(list[1].state, QStringLiteral("unauthorized"));
        QVERIFY(!list[1].isWireless());
        QVERIFY(!list[1].isOnline());
    }

    void devices_l_ignores_daemon_noise()
    {
        const QString out = QStringLiteral("* daemon not running; starting now at tcp:5037\r\n"
                                           "* daemon started successfully\r\n")
            + QString::fromLatin1(kDevicesL).replace(QStringLiteral("\n"), QStringLiteral("\r\n"));
        const auto list = sp::adbparse::parseDevicesL(out);
        QCOMPARE(list.size(), 2);
        QCOMPARE(list[0].model, QStringLiteral("Pixel_8_Pro"));
        QCOMPARE(list[1].state, QStringLiteral("unauthorized"));
        // No header at all -> nothing is trusted.
        QVERIFY(sp::adbparse::parseDevicesL(QStringLiteral("* daemon started successfully\n")).isEmpty());
    }

    // adb renames a duplicate mDNS service: "name (2)", so the serial itself holds a space.
    void devices_l_mdns_serial_with_space()
    {
        const auto list = sp::adbparse::parseDevicesL(QStringLiteral(
            "List of devices attached\n"
            "adb-2B141FDH2004G3-AbCdEf (2)._adb-tls-connect._tcp device product:husky model:Pixel_8_Pro device:husky transport_id:6\n"
            "adb-37011FDJH000A7-XyZ._adb-tls-connect._tcp offline transport_id:7\n"));
        QCOMPARE(list.size(), 2);
        QCOMPARE(list[0].serial, QStringLiteral("adb-2B141FDH2004G3-AbCdEf (2)._adb-tls-connect._tcp"));
        QVERIFY(list[0].isOnline());
        QVERIFY(list[0].isWireless());
        QCOMPARE(list[0].model, QStringLiteral("Pixel_8_Pro"));
        QCOMPARE(list[0].transportId, QStringLiteral("6"));
        QCOMPARE(list[1].serial, QStringLiteral("adb-37011FDJH000A7-XyZ._adb-tls-connect._tcp"));
        QCOMPARE(list[1].state, QStringLiteral("offline"));
    }

    // Quitting right after a tunnel removal was started: killing it would leave the port forwarded.
    void destroying_the_client_lets_a_tunnel_removal_finish()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString log = dir.filePath(QStringLiteral("adb.log"));
        qputenv("FAKE_ADB_LOG", log.toUtf8());
        auto adb = std::unique_ptr<sp::AdbClient>(makeFake());
        bool called = false;
        adb->run({"-s", "X", "forward", "--remove", "tcp:27183"}, 5000, [&called](sp::AdbResult) { called = true; });
        adb.reset();
        QVERIFY(!called);
        QFile f(log);
        QVERIFY(f.open(QIODevice::ReadOnly));
        QCOMPARE(QString::fromUtf8(f.readAll()).trimmed(), QStringLiteral("-s X forward --remove tcp:27183"));
    }

    void devices_l_from_fake_adb()
    {
        auto adb = std::unique_ptr<sp::AdbClient>(makeFake());
        const auto r = adb->runSync({"devices", "-l"}, 5000);
        QVERIFY2(r.ok(), qPrintable(r.combined()));
        const auto list = sp::adbparse::parseDevicesL(r.stdOut);
        QCOMPARE(list.size(), 2);
        QCOMPARE(list[0].model, QStringLiteral("Pixel_8_Pro"));
    }

    void mdns_parse()
    {
        const QString out = QStringLiteral(
            "List of discovered mdns services\n"
            "adb-2B141FDH2004G3-AbCdEf\t_adb-tls-connect._tcp\t192.168.1.5:5555\n"
            "adb-2B141FDH2004G3-AbCdEf\t_adb-tls-pairing._tcp\t192.168.1.5:37001\n"
            "Pixel-legacy\t_adb._tcp\t10.0.0.2:5555\n");
        const auto list = sp::adbparse::parseMdnsServices(out);
        QCOMPARE(list.size(), 3);
        QCOMPARE(list[0].name, QStringLiteral("adb-2B141FDH2004G3-AbCdEf"));
        QCOMPARE(list[0].type, QStringLiteral("_adb-tls-connect._tcp"));
        QCOMPARE(list[0].host, QStringLiteral("192.168.1.5"));
        QCOMPARE(list[0].port, 5555);
        QCOMPARE(list[1].port, 37001);
        QCOMPARE(list[2].type, QStringLiteral("_adb._tcp"));
        QCOMPARE(list[2].host, QStringLiteral("10.0.0.2"));

        auto adb = std::unique_ptr<sp::AdbClient>(makeFake());
        const auto r = adb->runSync({"mdns", "services"}, 5000);
        QVERIFY(r.ok());
        QCOMPARE(sp::adbparse::parseMdnsServices(r.stdOut).size(), 2);
    }

    void connect_ok_strings()
    {
        using namespace sp::adbparse;
        QVERIFY(connectSucceeded(QStringLiteral("connected to 192.168.1.5:5555")));
        QVERIFY(connectSucceeded(QStringLiteral("already connected to 192.168.1.5:5555\r\n")));
        QVERIFY(!connectSucceeded(QStringLiteral("failed to connect to 192.168.1.5:5555")));
        QVERIFY(!connectSucceeded(QStringLiteral("cannot connect to 192.168.1.5:5555: timed out")));
        QVERIFY(!connectSucceeded(QString()));
        QVERIFY(pairSucceeded(QStringLiteral("Successfully paired to 192.168.1.5:37001 [guid=adb-X]")));
        QVERIFY(!pairSucceeded(QStringLiteral("Failed: Wrong password or connection was dropped.")));
        QCOMPARE(getpropValue(QStringLiteral("Pixel 8 Pro\r\n")), QStringLiteral("Pixel 8 Pro"));
        QCOMPARE(getpropValue(QStringLiteral("\n  husky  \n")), QStringLiteral("husky"));
        QCOMPARE(getpropValue(QString()), QString());
    }

    void battery_level()
    {
        using sp::adbparse::batteryLevel;
        QCOMPARE(batteryLevel(QStringLiteral("Current Battery Service state:\n  AC powered: false\n"
                                             "  level: 87\n  scale: 100\n")),
                 87);
        QCOMPARE(batteryLevel(QStringLiteral("  level: 5\r\n")), 5);
        QCOMPARE(batteryLevel(QStringLiteral("  scale: 100\n")), -1);
        QCOMPARE(batteryLevel(QString()), -1);

        auto adb = std::unique_ptr<sp::AdbClient>(makeFake());
        const auto r = adb->runSync({"-s", "X", "shell", "dumpsys", "battery"}, 5000);
        QCOMPARE(batteryLevel(r.stdOut), 87);
        const auto m = adb->runSync({"-s", "X", "shell", "getprop", "ro.product.model"}, 5000);
        QCOMPARE(sp::adbparse::getpropValue(m.stdOut), QStringLiteral("Pixel 8 Pro"));
    }

    // Force Wireless reads the device's Wi-Fi address from `ip -f inet addr show wlan0`, else `ip route`.
    void parse_wlan_ip()
    {
        using sp::adbparse::parseWlanIp;
        const QString addrShow = QStringLiteral(
            "47: wlan0: <BROADCAST,MULTICAST,UP,LOWER_UP> mtu 1500 qdisc mq state UP group default qlen 3000\r\n"
            "    inet 192.168.1.190/24 brd 192.168.1.255 scope global wlan0\r\n"
            "       valid_lft forever preferred_lft forever\r\n");
        QCOMPARE(parseWlanIp(addrShow), QStringLiteral("192.168.1.190"));
        // `ip addr` of every interface: only a wlan* block counts (not lo, not the cellular rmnet).
        QCOMPARE(parseWlanIp(QStringLiteral("1: lo: <LOOPBACK,UP,LOWER_UP> mtu 65536\n"
                                            "    inet 127.0.0.1/8 scope host lo\n"
                                            "12: rmnet_data1: <UP,LOWER_UP> mtu 1500\n"
                                            "    inet 10.20.30.40/30 scope global rmnet_data1\n"
                                            "48: wlan1: <BROADCAST,UP,LOWER_UP> mtu 1500\n"
                                            "    inet 10.0.0.7/24 brd 10.0.0.255 scope global wlan1\n")),
                 QStringLiteral("10.0.0.7"));
        // `ip route`: the src of a wlan* route; a cellular route alone is no Wi-Fi address.
        QCOMPARE(parseWlanIp(QStringLiteral("10.20.30.40/30 dev rmnet_data1 proto kernel scope link src 10.20.30.41\n"
                                            "192.168.1.0/24 dev wlan0 proto kernel scope link src 192.168.1.190\n")),
                 QStringLiteral("192.168.1.190"));
        QCOMPARE(parseWlanIp(QStringLiteral("10.20.30.40/30 dev rmnet_data1 proto kernel scope link src 10.20.30.41\n")),
                 QString());
        QCOMPARE(parseWlanIp(QStringLiteral("Device \"wlan0\" does not exist.\n")), QString());
        QCOMPARE(parseWlanIp(QString()), QString());

        // The fake adb's canned replies, and its `nowlan` scenario (a phone without Wi-Fi).
        auto adb = std::unique_ptr<sp::AdbClient>(makeFake());
        const QStringList addrArgs{"-s", "X", "shell", "ip", "-f", "inet", "addr", "show", "wlan0"};
        const QStringList routeArgs{"-s", "X", "shell", "ip", "route"};
        QCOMPARE(parseWlanIp(adb->runSync(addrArgs, 5000).stdOut), QStringLiteral("192.168.1.190"));
        QCOMPARE(parseWlanIp(adb->runSync(routeArgs, 5000).stdOut), QStringLiteral("192.168.1.190"));
        const auto tcpip = adb->runSync({"-s", "X", "tcpip", "5555"}, 5000);
        QVERIFY(tcpip.ok());
        QCOMPARE(tcpip.combined(), QStringLiteral("restarting in TCP mode port: 5555"));
        qputenv("FAKE_ADB_SCENARIO", "noreverse,nowlan");
        const auto noAddr = adb->runSync(addrArgs, 5000);
        QCOMPARE(noAddr.exitCode, 1);
        QCOMPARE(parseWlanIp(noAddr.combined()), QString());
        const auto noRoute = adb->runSync(routeArgs, 5000);
        QVERIFY(noRoute.ok());
        QCOMPARE(parseWlanIp(noRoute.stdOut), QString());
        QCOMPARE(adb->runSync({"-s", "X", "reverse", "localabstract:scrcpy_1", "tcp:27183"}, 5000).exitCode, 1);
        qputenv("FAKE_ADB_SCENARIO", "usb");
        QCOMPARE(adb->runSync({"devices", "-l"}, 5000).stdOut,
                 QStringLiteral("List of devices attached\n2B141FDH2004G3         device usb:1-1 product:husky "
                                "model:Pixel_8_Pro device:husky transport_id:5\n"));
    }

    // ---- client --------------------------------------------------------------------------

    void run_async_connect()
    {
        auto adb = std::unique_ptr<sp::AdbClient>(makeFake());
        QSignalSpy started(adb.get(), &sp::AdbClient::commandStarted);
        QEventLoop loop;
        sp::AdbResult got;
        bool called = false;
        adb->run({"connect", "1.2.3.4:5555"}, 5000, [&](sp::AdbResult r) {
            got = r;
            called = true;
            loop.quit();
        });
        QTimer::singleShot(10000, &loop, &QEventLoop::quit);
        loop.exec();
        QVERIFY(called);
        QVERIFY2(got.ok(), qPrintable(got.combined()));
        QCOMPARE(got.combined(), QStringLiteral("connected to 1.2.3.4:5555"));
        QVERIFY(sp::adbparse::connectSucceeded(got.combined()));
        QCOMPARE(started.count(), 1);
        QCOMPARE(started.at(0).at(0).toString(), QStringLiteral("adb connect 1.2.3.4:5555"));
    }

    void run_async_timeout()
    {
        qputenv("FAKE_ADB_SCENARIO", "offline");
        auto adb = std::unique_ptr<sp::AdbClient>(makeFake());
        QEventLoop loop;
        sp::AdbResult got;
        QElapsedTimer t;
        t.start();
        adb->run({"connect", "1.2.3.4:5555"}, 500, [&](sp::AdbResult r) {
            got = r;
            loop.quit();
        });
        QTimer::singleShot(10000, &loop, &QEventLoop::quit);
        loop.exec();
        QVERIFY(got.timedOut);
        QVERIFY(!got.ok());
        QVERIFY2(t.elapsed() < 2000, qPrintable(QString::number(t.elapsed())));
    }

    // The process exits before the timeout, but the event loop is blocked past the deadline, so the
    // timeout timer and the process's finished() are both pending when it resumes. A child that exited
    // on its own is never reported as timed out, whichever of the two is delivered first.
    void run_async_exit_beats_late_timeout()
    {
        auto adb = std::unique_ptr<sp::AdbClient>(makeFake());
        for (int i = 0; i < 3; ++i) {
            QEventLoop loop;
            sp::AdbResult got;
            bool called = false;
            adb->run({"connect", "1.2.3.4:5555"}, 50, [&](sp::AdbResult r) {
                got = r;
                called = true;
                loop.quit();
            });
            QThread::msleep(2500);   // the fake adb starts, prints and exits meanwhile
            QTimer::singleShot(10000, &loop, &QEventLoop::quit);
            if (!called)
                loop.exec();
            QVERIFY(called);
            QVERIFY2(!got.timedOut, qPrintable(QString::number(i)));
            QVERIFY2(got.ok(), qPrintable(got.combined()));
            QCOMPARE(got.combined(), QStringLiteral("connected to 1.2.3.4:5555"));
        }
    }

    void destroying_client_reaps_running_commands()
    {
        QTest::failOnWarning(QRegularExpression(QStringLiteral("Destroyed while process")));
        qputenv("FAKE_ADB_SCENARIO", "offline");   // `connect` sleeps 10 s
        auto adb = std::unique_ptr<sp::AdbClient>(makeFake());
        bool called = false;
        adb->run({"connect", "1.2.3.4:5555"}, 0, [&](sp::AdbResult) { called = true; });
        QTRY_VERIFY_WITH_TIMEOUT(adb->findChild<QProcess*>() && adb->findChild<QProcess*>()->state() == QProcess::Running,
                                 5000);
        QElapsedTimer t;
        t.start();
        adb.reset();
        QVERIFY2(t.elapsed() < 3000, qPrintable(QString::number(t.elapsed())));
        QTest::qWait(50);
        QVERIFY(!called);
    }

    void run_sync_timeout()
    {
        qputenv("FAKE_ADB_SCENARIO", "offline");
        auto adb = std::unique_ptr<sp::AdbClient>(makeFake());
        QElapsedTimer t;
        t.start();
        const auto r = adb->runSync({"connect", "1.2.3.4:5555"}, 500);
        QVERIFY(r.timedOut);
        QVERIFY(!r.ok());
        QVERIFY(!r.failedToStart);
        QVERIFY2(t.elapsed() < 2000, qPrintable(QString::number(t.elapsed())));
    }

    void run_sync_from_worker_thread()
    {
        auto adb = std::unique_ptr<sp::AdbClient>(makeFake());
        sp::AdbResult got;
        QThread* worker = QThread::create([&] { got = adb->runSync({"connect", "5.6.7.8:5555"}, 5000); });
        worker->start();
        QVERIFY(worker->wait(10000));
        delete worker;
        QVERIFY(got.ok());
        QCOMPARE(got.combined(), QStringLiteral("connected to 5.6.7.8:5555"));
    }

    void missing_program()
    {
        sp::AdbClient adb(QStringLiteral("definitely-not-here"));
        const auto r = adb.runSync({"devices", "-l"}, 2000);
        QVERIFY(r.failedToStart);
        QVERIFY(!r.ok());

        QEventLoop loop;
        sp::AdbResult got;
        adb.run({"devices", "-l"}, 2000, [&](sp::AdbResult res) {
            got = res;
            loop.quit();
        });
        QTimer::singleShot(5000, &loop, &QEventLoop::quit);
        loop.exec();
        QVERIFY(got.failedToStart);
        QVERIFY(!got.ok());
    }

    void display_command()
    {
        auto adb = std::unique_ptr<sp::AdbClient>(makeFake());
        QCOMPARE(adb->program(), QStringLiteral(TESTS_PYTHON));
        QCOMPARE(adb->prefixArgs(), QStringList{fakeAdbPath()});
        const QString d = adb->displayCommand({"-s", "X", "push", "a.jar", "/data/local/tmp/s.jar"});
        QCOMPARE(d, QStringLiteral("adb -s X push a.jar /data/local/tmp/s.jar"));
        QVERIFY(!d.contains(QStringLiteral("python")));
        QCOMPARE(adb->displayCommand({"push", "C:/my files/a.jar", "b"}),
                 QStringLiteral("adb push \"C:/my files/a.jar\" b"));
    }

    void locate_bundled_adb_fallback()
    {
        const QString dir = QCoreApplication::applicationDirPath();
#ifdef Q_OS_WIN
        const QString exe = QStringLiteral("adb.exe");
#else
        const QString exe = QStringLiteral("adb");
#endif
        if (QFile::exists(dir + "/adb/" + exe) || QFile::exists(dir + "/" + exe))
            QSKIP("an adb binary sits next to the test executable");
        QCOMPARE(sp::AdbClient::locateBundledAdb(), QStringLiteral("adb"));
    }

    void long_running_merges_channels()
    {
        auto adb = std::unique_ptr<sp::AdbClient>(makeFake());
        QSignalSpy started(adb.get(), &sp::AdbClient::commandStarted);
        QProcess* p = adb->startLongRunning({"push", "a", "b"}, adb.get());
        QVERIFY(p != nullptr);
        QCOMPARE(p->processChannelMode(), QProcess::MergedChannels);
        QVERIFY(p->waitForFinished(5000));
        QCOMPARE(p->exitCode(), 0);
        QCOMPARE(QString::fromUtf8(p->readAll()).trimmed(), QStringLiteral("a: 1 file pushed"));
        QCOMPARE(started.count(), 1);
    }

    // ---- fake adb contract used by later tasks -------------------------------------------

    void fake_adb_scenarios()
    {
        auto adb = std::unique_ptr<sp::AdbClient>(makeFake());
        QVERIFY(adb->runSync({"-s", "X", "forward", "tcp:27183", "localabstract:scrcpy_1"}, 5000).ok());
        QVERIFY(adb->runSync({"-s", "X", "forward", "--remove", "tcp:27183"}, 5000).ok());
        QVERIFY(adb->runSync({"-s", "X", "reverse", "localabstract:scrcpy_1", "tcp:27183"}, 5000).ok());
        const auto unhandled = adb->runSync({"frobnicate"}, 5000);
        QCOMPARE(unhandled.exitCode, 1);
        QVERIFY(unhandled.combined().contains(QStringLiteral("fake_adb: unhandled")));

        qputenv("FAKE_ADB_SCENARIO", "noreverse");
        QCOMPARE(adb->runSync({"-s", "X", "reverse", "localabstract:scrcpy_1", "tcp:27183"}, 5000).exitCode, 1);
        QVERIFY(adb->runSync({"-s", "X", "forward", "tcp:27183", "localabstract:scrcpy_1"}, 5000).ok());

        qputenv("FAKE_ADB_SCENARIO", "pushfail");
        const auto push = adb->runSync({"-s", "X", "push", "a", "b"}, 5000);
        QCOMPARE(push.exitCode, 1);
        QVERIFY(push.combined().contains(QStringLiteral("adb: error: failed to copy")));

        qputenv("FAKE_ADB_SCENARIO", "servercrash");
        const auto crash = adb->runSync({"-s", "X", "shell", "CLASSPATH=/data/local/tmp/s.jar", "app_process", "/",
                                         "com.genymobile.scrcpy.Server", "3.3.4"},
                                        5000);
        QCOMPARE(crash.exitCode, 1);
        QVERIFY(crash.combined().contains(QStringLiteral("[server] ERROR: boom")));
    }

    void fake_adb_log()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString log = dir.filePath(QStringLiteral("adb.log"));
        qputenv("FAKE_ADB_LOG", log.toLocal8Bit());
        auto adb = std::unique_ptr<sp::AdbClient>(makeFake());
        QVERIFY(adb->runSync({"-s", "X", "forward", "--remove", "tcp:27183"}, 5000).ok());
        QVERIFY(adb->runSync({"devices", "-l"}, 5000).ok());
        QFile f(log);
        QVERIFY(f.open(QIODevice::ReadOnly | QIODevice::Text));
        const QStringList lines = QString::fromUtf8(f.readAll()).split('\n', Qt::SkipEmptyParts);
        QCOMPARE(lines, (QStringList{"-s X forward --remove tcp:27183", "devices -l"}));
    }

    // Concurrent fake adbs must not lose each other's log lines (Discovery connects in parallel).
    void fake_adb_log_concurrent()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString log = dir.filePath(QStringLiteral("adb.log"));
        qputenv("FAKE_ADB_LOG", log.toLocal8Bit());
        auto adb = std::unique_ptr<sp::AdbClient>(makeFake());
        constexpr int kRuns = 20;
        int done = 0;
        int ok = 0;
        for (int i = 0; i < kRuns; ++i) {
            adb->run({"connect", QStringLiteral("10.0.0.%1:5555").arg(i)}, 60000, [&](sp::AdbResult r) {
                ++done;
                if (r.ok())
                    ++ok;
            });
        }
        QTRY_COMPARE_WITH_TIMEOUT(done, kRuns, 60000);
        QCOMPARE(ok, kRuns);
        QFile f(log);
        QVERIFY(f.open(QIODevice::ReadOnly | QIODevice::Text));
        const QStringList lines = QString::fromUtf8(f.readAll()).split('\n', Qt::SkipEmptyParts);
        QCOMPARE(lines.size(), kRuns);
        for (int i = 0; i < kRuns; ++i)
            QCOMPARE(lines.count(QStringLiteral("connect 10.0.0.%1:5555").arg(i)), 1);
    }
};

QTEST_MAIN(AdbTest)
#include "adb_test.moc"
