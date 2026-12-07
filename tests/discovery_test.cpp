#include "sp/DeviceStore.h"
#include "sp/Discovery.h"
#include "sp/adb/AdbClient.h"

#include <QElapsedTimer>
#include <QFile>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest>

#include <memory>

namespace {

sp::AdbClient* makeFakeAdb(QObject* parent)
{
    return new sp::AdbClient(QStringLiteral(TESTS_PYTHON), {QStringLiteral(TESTS_DIR "/fake_adb.py")}, parent);
}

// Captures the payload of Discovery::finished (lambda connection: no metatype registration needed).
struct FinishedProbe
{
    int count = 0;
    QList<sp::DiscoveredDevice> online;
    QStringList unreachable;

    void attach(sp::Discovery* d)
    {
        QObject::connect(d, &sp::Discovery::finished, d,
                         [this](const QList<sp::DiscoveredDevice>& on, const QStringList& un) {
                             ++count;
                             online = on;
                             unreachable = un;
                         });
    }
};

QStringList readLog(const QString& path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text))
        return {};
    QStringList lines = QString::fromUtf8(f.readAll()).split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    for (QString& line : lines)
        line = line.trimmed();
    return lines;
}

} // namespace

class DiscoveryTest : public QObject
{
    Q_OBJECT

private slots:
    void cleanup()
    {
        qunsetenv("FAKE_ADB_SCENARIO");
        qunsetenv("FAKE_ADB_LOG");
    }

    void parallel_connects_do_not_serialize()
    {
        qputenv("FAKE_ADB_SCENARIO", "offline"); // every `connect` sleeps 10 s
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        sp::DeviceStore store(dir.filePath(QStringLiteral("devices.json")));
        const QStringList endpoints{QStringLiteral("10.0.0.1:5555"), QStringLiteral("10.0.0.2:5555"),
                                    QStringLiteral("10.0.0.3:5555")};
        for (const QString& ep : endpoints)
            store.remember(ep);
        QCOMPARE(store.autoConnectEndpoints().size(), 3);

        QObject owner;
        auto* adb = makeFakeAdb(&owner);
        sp::Discovery discovery(adb, &store);
        FinishedProbe probe;
        probe.attach(&discovery);

        QElapsedTimer clock;
        clock.start();
        discovery.run();
        QVERIFY(discovery.isRunning());
        QTRY_COMPARE_WITH_TIMEOUT(probe.count, 1, 8000);
        QVERIFY2(clock.elapsed() < 5000, qPrintable(QStringLiteral("took %1 ms").arg(clock.elapsed())));
        QVERIFY(!discovery.isRunning());

        QStringList unreachable = probe.unreachable;
        unreachable.sort();
        QCOMPARE(unreachable, endpoints);
    }

    void online_device_is_remembered_and_enriched()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        sp::DeviceStore store(dir.filePath(QStringLiteral("devices.json")));
        QVERIFY(!store.byEndpoint(QStringLiteral("192.168.1.190:5555")).has_value());

        QObject owner;
        auto* adb = makeFakeAdb(&owner);
        sp::Discovery discovery(adb, &store);
        discovery.setRememberNewDevices(true);
        FinishedProbe probe;
        probe.attach(&discovery);
        QSignalSpy logSpy(&discovery, &sp::Discovery::log);

        discovery.run();
        QTRY_COMPARE_WITH_TIMEOUT(probe.count, 1, 10000);

        QVERIFY(probe.unreachable.isEmpty());
        QCOMPARE(probe.online.size(), 1); // the unauthorized USB device is not online
        const sp::DiscoveredDevice& d = probe.online.first();
        QCOMPARE(d.entry.serial, QStringLiteral("192.168.1.190:5555"));
        QCOMPARE(d.model, QStringLiteral("Pixel 8 Pro"));
        QCOMPARE(d.manufacturer, QStringLiteral("Google"));
        QCOMPARE(d.android, QStringLiteral("16"));
        QCOMPARE(d.hwSerial, QStringLiteral("2B141FDH2004G3"));
        QCOMPARE(d.battery, 87);

        const auto rec = store.byEndpoint(QStringLiteral("192.168.1.190:5555"));
        QVERIFY(rec.has_value());
        QCOMPARE(rec->id, QStringLiteral("2B141FDH2004G3"));
        QCOMPARE(rec->model, QStringLiteral("Pixel 8 Pro"));
        QCOMPARE(rec->manufacturer, QStringLiteral("Google"));
        QCOMPARE(rec->android, QStringLiteral("16"));
        QVERIFY(logSpy.count() >= 1);
        bool hinted = false;   // the unauthorized USB device is named, with what to do about it
        for (const QList<QVariant>& args : std::as_const(logSpy)) {
            const QString line = args.first().toString();
            hinted = hinted || (line.contains(QStringLiteral("2B141FDH2004G3")) && line.contains(QStringLiteral("USB debugging")));
        }
        QVERIFY(hinted);
    }

    void only_known_devices_are_remembered_by_default()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        QObject owner;
        auto* adb = makeFakeAdb(&owner);

        // Unknown device: listed online, but the store stays empty.
        sp::DeviceStore store(dir.filePath(QStringLiteral("devices.json")));
        {
            sp::Discovery discovery(adb, &store);
            FinishedProbe probe;
            probe.attach(&discovery);
            discovery.run();
            QTRY_COMPARE_WITH_TIMEOUT(probe.count, 1, 10000);
            QCOMPARE(probe.online.size(), 1);
            QVERIFY(store.devices().isEmpty());
        }

        // Known by endpoint (an imported "ep:" record): refreshed and merged into the hw record.
        store.remember(QStringLiteral("192.168.1.190:5555"));
        QCOMPARE(store.devices().first().id, QStringLiteral("ep:192.168.1.190:5555"));
        {
            sp::Discovery discovery(adb, &store);
            FinishedProbe probe;
            probe.attach(&discovery);
            discovery.run();
            QTRY_COMPARE_WITH_TIMEOUT(probe.count, 1, 10000);
        }
        QCOMPARE(store.devices().size(), 1);
        QCOMPARE(store.devices().first().id, QStringLiteral("2B141FDH2004G3"));
        QCOMPARE(store.devices().first().model, QStringLiteral("Pixel 8 Pro"));
        QVERIFY(store.devices().first().lastSeen.isValid());

        // Known by hardware serial under another endpoint (new DHCP lease): the endpoint is added.
        sp::DeviceStore byHw(dir.filePath(QStringLiteral("hw.json")));
        byHw.remember(QStringLiteral("10.0.0.50:5555"), QStringLiteral("2B141FDH2004G3"));
        {
            sp::Discovery discovery(adb, &byHw);
            FinishedProbe probe;
            probe.attach(&discovery);
            discovery.run();
            QTRY_COMPARE_WITH_TIMEOUT(probe.count, 1, 10000);
        }
        QCOMPARE(byHw.devices().size(), 1);
        QVERIFY(byHw.devices().first().endpoints.contains(QStringLiteral("192.168.1.190:5555")));
    }

    void extra_endpoints_are_connected()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString logPath = dir.filePath(QStringLiteral("adb.log"));
        qputenv("FAKE_ADB_LOG", logPath.toLocal8Bit());
        sp::DeviceStore store(dir.filePath(QStringLiteral("devices.json")));
        store.remember(QStringLiteral("10.0.0.9:5555"));

        QObject owner;
        auto* adb = makeFakeAdb(&owner);
        sp::Discovery discovery(adb, &store);
        FinishedProbe probe;
        probe.attach(&discovery);

        discovery.run({QStringLiteral("10.0.0.8:5555"), QStringLiteral("10.0.0.9:5555")});
        QTRY_COMPARE_WITH_TIMEOUT(probe.count, 1, 10000);
        QVERIFY(probe.unreachable.isEmpty());

        const QStringList lines = readLog(logPath);
        QCOMPARE(lines.count(QStringLiteral("connect 10.0.0.9:5555")), 1); // de-duplicated
        QCOMPARE(lines.count(QStringLiteral("connect 10.0.0.8:5555")), 1);
        QCOMPARE(lines.count(QStringLiteral("devices -l")), 1);
    }

    void reentrant_ignored()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString logPath = dir.filePath(QStringLiteral("adb.log"));
        qputenv("FAKE_ADB_LOG", logPath.toLocal8Bit());
        sp::DeviceStore store(dir.filePath(QStringLiteral("devices.json")));
        store.remember(QStringLiteral("10.0.0.1:5555"));

        QObject owner;
        auto* adb = makeFakeAdb(&owner);
        sp::Discovery discovery(adb, &store);
        FinishedProbe probe;
        probe.attach(&discovery);

        discovery.run();
        discovery.run();
        discovery.run({QStringLiteral("10.0.0.2:5555")});
        QTRY_COMPARE_WITH_TIMEOUT(probe.count, 1, 10000);
        QTest::qWait(300);
        QCOMPARE(probe.count, 1);

        const QStringList lines = readLog(logPath);
        QCOMPARE(lines.count(QStringLiteral("connect 10.0.0.1:5555")), 1);
        QCOMPARE(lines.count(QStringLiteral("connect 10.0.0.2:5555")), 0);
        QCOMPARE(lines.count(QStringLiteral("devices -l")), 1);

        // Once finished, a new run is accepted again.
        discovery.run();
        QTRY_COMPARE_WITH_TIMEOUT(probe.count, 2, 10000);
    }

    void missing_adb_still_finishes()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        sp::DeviceStore store(dir.filePath(QStringLiteral("devices.json")));
        store.remember(QStringLiteral("10.0.0.1:5555"));

        QObject owner;
        auto* adb = new sp::AdbClient(QStringLiteral("definitely-not-here-adb"), {}, &owner);
        sp::Discovery discovery(adb, &store);
        FinishedProbe probe;
        probe.attach(&discovery);

        discovery.run();
        QCOMPARE(probe.count, 0); // never finishes synchronously inside run()
        QTRY_COMPARE_WITH_TIMEOUT(probe.count, 1, 5000);
        QVERIFY(probe.online.isEmpty());
        QCOMPARE(probe.unreachable, QStringList{QStringLiteral("10.0.0.1:5555")});
        QVERIFY(!discovery.isRunning());
    }

    void destroyed_while_running_is_safe()
    {
        qputenv("FAKE_ADB_SCENARIO", "offline");
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        sp::DeviceStore store(dir.filePath(QStringLiteral("devices.json")));
        store.remember(QStringLiteral("10.0.0.1:5555"));

        QObject owner;
        auto* adb = makeFakeAdb(&owner);
        {
            sp::Discovery discovery(adb, &store);
            discovery.run();
            QTest::qWait(100);
        }
        QTest::qWait(3500); // the connect times out and its callback must not touch the dead Discovery
    }
};

QTEST_GUILESS_MAIN(DiscoveryTest)
#include "discovery_test.moc"
