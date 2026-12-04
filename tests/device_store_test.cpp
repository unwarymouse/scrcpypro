#include "sp/DeviceRecord.h"
#include "sp/DeviceStore.h"

#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QtTest>

namespace {

void writeFile(const QString& path, const QByteArray& bytes)
{
    QFile f(path);
    QVERIFY(f.open(QIODevice::WriteOnly | QIODevice::Truncate));
    QCOMPARE(f.write(bytes), qint64(bytes.size()));
}

QByteArray readFile(const QString& path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return {};
    return f.readAll();
}

} // namespace

class DeviceStoreTest : public QObject
{
    Q_OBJECT

private slots:
    void load_missing_file_ok_empty()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString path = dir.filePath("devices.json");
        sp::DeviceStore store(path);
        QVERIFY(store.load());
        QVERIFY(store.devices().isEmpty());
        QVERIFY(!QFileInfo::exists(path));   // loading never creates the file
    }

    void remember_creates_ep_record()
    {
        QTemporaryDir dir;
        sp::DeviceStore store(dir.filePath("devices.json"));
        QSignalSpy spy(&store, &sp::DeviceStore::changed);

        const QDateTime before = QDateTime::currentDateTimeUtc().addSecs(-1);
        const sp::DeviceRecord r = store.remember("192.168.1.5:5555");
        QCOMPARE(r.id, QStringLiteral("ep:192.168.1.5:5555"));
        QVERIFY(!r.hasHardwareId());
        QCOMPARE(r.endpoints, QStringList{"192.168.1.5:5555"});
        QVERIFY(r.autoConnect);
        QVERIFY(!r.autoMirror);
        QVERIFY(r.lastSeen.isValid());
        QVERIFY(r.lastSeen >= before);
        QCOMPARE(spy.count(), 1);

        QCOMPARE(store.devices().size(), 1);
        QVERIFY(store.byId("ep:192.168.1.5:5555").has_value());
        const auto found = store.byEndpoint("192.168.1.5:5555");
        QVERIFY(found.has_value());
        QCOMPARE(found->id, r.id);
        QVERIFY(!store.byEndpoint("192.168.1.6:5555").has_value());

        // seeing it again does not create a second record
        store.remember("192.168.1.5:5555");
        QCOMPARE(store.devices().size(), 1);
    }

    void remember_merges_into_hw_record()
    {
        QTemporaryDir dir;
        sp::DeviceStore store(dir.filePath("devices.json"));

        // the plain endpoint is seen first (e.g. a legacy import), and the user names it
        store.remember("192.168.1.5:5555");
        store.rename("ep:192.168.1.5:5555", "Living room");
        {
            sp::DeviceRecord ep = *store.byId("ep:192.168.1.5:5555");
            ep.autoConnect = false;
            ep.autoMirror = true;
            ep.optionsOverride = QJsonObject{{"bitrateMbps", 2}};
            store.upsert(ep);
        }
        QCOMPARE(store.devices().size(), 1);

        // then the same endpoint answers with its hardware serial
        const sp::DeviceRecord r =
            store.remember("192.168.1.5:5555", "HW123", "Pixel 8 Pro", "Google", "15");
        QCOMPARE(store.devices().size(), 1);
        QCOMPARE(r.id, QStringLiteral("HW123"));
        QVERIFY(r.hasHardwareId());
        QCOMPARE(r.endpoints, QStringList{"192.168.1.5:5555"});
        QCOMPARE(r.nickname, QStringLiteral("Living room"));
        QCOMPARE(r.model, QStringLiteral("Pixel 8 Pro"));
        QCOMPARE(r.manufacturer, QStringLiteral("Google"));
        QCOMPARE(r.android, QStringLiteral("15"));
        QVERIFY(!r.autoConnect);   // a freshly created hw record takes the ep record's flags
        QVERIFY(r.autoMirror);
        QCOMPARE(r.optionsOverride, (QJsonObject{{"bitrateMbps", 2}}));
        QVERIFY(!store.byId("ep:192.168.1.5:5555").has_value());
        QCOMPARE(store.byEndpoint("192.168.1.5:5555")->id, QStringLiteral("HW123"));

        // an existing hw record absorbs an ep record, keeps both endpoint lists, and fills the
        // fields it lacks from the ep record
        store.remember("10.0.0.2:5555", "HW999");
        store.remember("10.0.0.3:5555");
        {
            sp::DeviceRecord ep = *store.byId("ep:10.0.0.3:5555");
            ep.nickname = "Kitchen";
            ep.model = "Pixel 7";
            ep.manufacturer = "Google";
            ep.android = "14";
            ep.usbSerial = "USB-OLD";
            ep.optionsOverride = QJsonObject{{"maxSize", 720}};
            store.upsert(ep);
        }
        QCOMPARE(store.devices().size(), 3);
        const sp::DeviceRecord merged = store.remember("10.0.0.3:5555", "HW999");
        QCOMPARE(store.devices().size(), 2);
        QCOMPARE(merged.id, QStringLiteral("HW999"));
        QCOMPARE(merged.endpoints, (QStringList{"10.0.0.3:5555", "10.0.0.2:5555"}));
        QCOMPARE(merged.nickname, QStringLiteral("Kitchen"));
        QCOMPARE(merged.model, QStringLiteral("Pixel 7"));
        QCOMPARE(merged.manufacturer, QStringLiteral("Google"));
        QCOMPARE(merged.android, QStringLiteral("14"));
        QCOMPARE(merged.usbSerial, QStringLiteral("USB-OLD"));
        QCOMPARE(merged.optionsOverride, (QJsonObject{{"maxSize", 720}}));
        QVERIFY(merged.autoConnect);   // an existing hw record keeps its own flags
        QVERIFY(!store.byId("ep:10.0.0.3:5555").has_value());

        // where both records have a value, the hw record's wins
        {
            sp::DeviceRecord hw = *store.byId("HW999");
            hw.nickname = "Office";
            hw.model = "Pixel 9";
            hw.manufacturer = "Alphabet";
            hw.android = "16";
            hw.usbSerial = "USB-HW";
            hw.optionsOverride = QJsonObject{{"maxFps", 30}};
            store.upsert(hw);
        }
        store.remember("10.0.0.4:5555");
        {
            sp::DeviceRecord ep = *store.byId("ep:10.0.0.4:5555");
            ep.nickname = "Garage";
            ep.model = "Pixel 6";
            ep.manufacturer = "Google";
            ep.android = "13";
            ep.usbSerial = "USB-EP";
            ep.optionsOverride = QJsonObject{{"maxSize", 480}};
            store.upsert(ep);
        }
        const sp::DeviceRecord hwWins = store.remember("10.0.0.4:5555", "HW999");
        QCOMPARE(store.devices().size(), 2);
        QCOMPARE(hwWins.nickname, QStringLiteral("Office"));
        QCOMPARE(hwWins.model, QStringLiteral("Pixel 9"));
        QCOMPARE(hwWins.manufacturer, QStringLiteral("Alphabet"));
        QCOMPARE(hwWins.android, QStringLiteral("16"));
        QCOMPARE(hwWins.usbSerial, QStringLiteral("USB-HW"));
        QCOMPARE(hwWins.optionsOverride, (QJsonObject{{"maxFps", 30}}));
        QCOMPARE(hwWins.endpoints.first(), QStringLiteral("10.0.0.4:5555"));
        QVERIFY(!store.byId("ep:10.0.0.4:5555").has_value());
    }

    void remember_moves_endpoint_to_front()
    {
        QTemporaryDir dir;
        sp::DeviceStore store(dir.filePath("devices.json"));
        store.remember("10.0.0.2:5555", "HW1");
        store.remember("10.0.0.3:5555", "HW1");
        QCOMPARE(store.byId("HW1")->endpoints, (QStringList{"10.0.0.3:5555", "10.0.0.2:5555"}));

        store.remember("10.0.0.2:5555", "HW1");
        QCOMPARE(store.byId("HW1")->endpoints, (QStringList{"10.0.0.2:5555", "10.0.0.3:5555"}));

        // a sighting without a serial updates the record that already owns the endpoint
        store.remember("10.0.0.3:5555");
        QCOMPARE(store.devices().size(), 1);
        QCOMPARE(store.byId("HW1")->endpoints, (QStringList{"10.0.0.3:5555", "10.0.0.2:5555"}));

        // an ip:port belongs to one device at a time: another serial claiming it takes it over
        store.remember("10.0.0.3:5555", "HW2");
        QCOMPARE(store.byId("HW1")->endpoints, QStringList{"10.0.0.2:5555"});
        QCOMPARE(store.byId("HW2")->endpoints, QStringList{"10.0.0.3:5555"});
        QCOMPARE(store.byEndpoint("10.0.0.3:5555")->id, QStringLiteral("HW2"));

        // a USB sighting (no endpoint) records the usb serial
        const sp::DeviceRecord usb = store.remember({}, "USB77");
        QCOMPARE(usb.id, QStringLiteral("USB77"));
        QVERIFY(usb.endpoints.isEmpty());
        QCOMPARE(usb.usbSerial, QStringLiteral("USB77"));
        QCOMPARE(usb.primaryEndpoint(), QStringLiteral("USB77"));

        // nothing to remember
        QSignalSpy spy(&store, &sp::DeviceStore::changed);
        QVERIFY(store.remember({}).id.isEmpty());
        QCOMPARE(spy.count(), 0);
    }

    void forget_rename_persist()
    {
        QTemporaryDir dir;
        const QString path = dir.filePath("devices.json");
        {
            sp::DeviceStore store(path);
            store.remember("10.0.0.2:5555", "KEEP", "Pixel 8 Pro", "Google", "15");
            store.remember("10.0.0.9:5555", "GONE");
            QSignalSpy spy(&store, &sp::DeviceStore::changed);
            store.rename("KEEP", "Desk phone");
            store.forget("GONE");
            QCOMPARE(spy.count(), 2);
            store.forget("does-not-exist");
            store.rename("does-not-exist", "x");
            QCOMPARE(spy.count(), 2);

            sp::DeviceRecord r = *store.byId("KEEP");
            r.autoConnect = false;
            r.autoMirror = true;
            r.optionsOverride = QJsonObject{{"bitrateMbps", 4}};
            r.lastSeen = QDateTime::fromString("2026-10-03T12:34:56.789Z", Qt::ISODateWithMs);
            store.upsert(r);
            QVERIFY(store.save());
        }
        sp::DeviceStore reloaded(path);
        QVERIFY(reloaded.load());
        QCOMPARE(reloaded.devices().size(), 1);
        const sp::DeviceRecord r = reloaded.devices().first();
        QCOMPARE(r.id, QStringLiteral("KEEP"));
        QCOMPARE(r.nickname, QStringLiteral("Desk phone"));
        QCOMPARE(r.displayName(), QStringLiteral("Desk phone"));
        QCOMPARE(r.model, QStringLiteral("Pixel 8 Pro"));
        QCOMPARE(r.manufacturer, QStringLiteral("Google"));
        QCOMPARE(r.android, QStringLiteral("15"));
        QCOMPARE(r.endpoints, QStringList{"10.0.0.2:5555"});
        QVERIFY(!r.autoConnect);
        QVERIFY(r.autoMirror);
        QCOMPARE(r.optionsOverride, (QJsonObject{{"bitrateMbps", 4}}));
        QCOMPARE(r.lastSeen, QDateTime::fromString("2026-10-03T12:34:56.789Z", Qt::ISODateWithMs));
        QVERIFY(!reloaded.byId("GONE").has_value());

        // reloading replaces the in-memory state
        sp::DeviceStore other(path);
        other.remember("10.9.9.9:5555");
        QVERIFY(other.load());
        QCOMPARE(other.devices().size(), 1);
        QVERIFY(!other.byEndpoint("10.9.9.9:5555").has_value());
    }

    void display_name_fallbacks()
    {
        sp::DeviceRecord r;
        r.id = "HW1";
        QCOMPARE(r.displayName(), QStringLiteral("HW1"));
        QCOMPARE(r.primaryEndpoint(), QString());
        r.usbSerial = "USB1";
        QCOMPARE(r.primaryEndpoint(), QStringLiteral("USB1"));
        r.endpoints = {"10.0.0.1:5555", "10.0.0.2:5555"};
        QCOMPARE(r.displayName(), QStringLiteral("10.0.0.1:5555"));
        QCOMPARE(r.primaryEndpoint(), QStringLiteral("10.0.0.1:5555"));
        r.model = "Pixel 8 Pro";
        QCOMPARE(r.displayName(), QStringLiteral("Pixel 8 Pro"));
        r.nickname = "Desk";
        QCOMPARE(r.displayName(), QStringLiteral("Desk"));

        const sp::DeviceRecord back = sp::DeviceRecord::fromJson(r.toJson());
        QCOMPARE(back.toJson(), r.toJson());
        QCOMPARE(back.usbSerial, QStringLiteral("USB1"));
        QCOMPARE(back.endpoints, r.endpoints);
        QVERIFY(back.autoConnect);
        QVERIFY(!back.lastSeen.isValid());
    }

    void devices_sorted_and_auto_connect()
    {
        QTemporaryDir dir;
        sp::DeviceStore store(dir.filePath("devices.json"));
        auto rec = [](const QString& id, const QStringList& eps, int day, bool autoConnect) {
            sp::DeviceRecord r;
            r.id = id;
            r.endpoints = eps;
            r.autoConnect = autoConnect;
            if (day > 0)
                r.lastSeen = QDateTime::fromString(QStringLiteral("2026-09-%1T10:00:00Z").arg(day, 2, 10, QLatin1Char('0')), Qt::ISODate);
            return r;
        };
        store.upsert(rec("OLD", {"10.0.0.1:5555"}, 1, true));
        store.upsert(rec("NEVER", {"10.0.0.4:5555"}, 0, true));
        store.upsert(rec("NEW", {"10.0.0.2:5555", "10.0.0.3:5555"}, 20, true));
        store.upsert(rec("OFF", {"10.0.0.5:5555"}, 25, false));

        QStringList order;
        for (const auto& r : store.devices())
            order << r.id;
        QCOMPARE(order, (QStringList{"OFF", "NEW", "OLD", "NEVER"}));
        QCOMPARE(store.autoConnectEndpoints(),
                 (QStringList{"10.0.0.2:5555", "10.0.0.3:5555", "10.0.0.1:5555", "10.0.0.4:5555"}));

        // upsert replaces by id
        store.upsert(rec("OLD", {"10.0.0.7:5555"}, 1, true));
        QCOMPARE(store.devices().size(), 4);
        QCOMPARE(store.byId("OLD")->endpoints, QStringList{"10.0.0.7:5555"});
    }

    void import_legacy()
    {
        QTemporaryDir dir;
        const QString legacy = dir.filePath("scrcpy_gui_settings.json");
        const QByteArray legacyBytes =
            R"({"ui_font_family":"Arial","ui_font_size":12,"force_wireless_adb":true,)"
            R"("known_devices":["192.168.1.190:5555","junk","192.168.1.190:5555"]})";
        writeFile(legacy, legacyBytes);
        const QDateTime legacyMtime = QFileInfo(legacy).lastModified();

        sp::DeviceStore store(dir.filePath("devices.json"));
        QSignalSpy spy(&store, &sp::DeviceStore::changed);
        QCOMPARE(store.importLegacy(legacy), 1);
        QCOMPARE(spy.count(), 1);
        QCOMPARE(store.devices().size(), 1);
        const sp::DeviceRecord r = store.devices().first();
        QCOMPARE(r.id, QStringLiteral("ep:192.168.1.190:5555"));
        QCOMPARE(r.endpoints, QStringList{"192.168.1.190:5555"});
        QVERIFY(r.autoConnect);

        QCOMPARE(store.importLegacy(legacy), 0);
        QCOMPARE(spy.count(), 1);
        QCOMPARE(store.devices().size(), 1);

        // the legacy file is never written
        QCOMPARE(readFile(legacy), legacyBytes);
        QCOMPARE(QFileInfo(legacy).lastModified(), legacyMtime);
        QVERIFY(!QFileInfo::exists(legacy + ".tmp"));
    }

    void import_legacy_skips_known_and_bad_input()
    {
        QTemporaryDir dir;
        sp::DeviceStore store(dir.filePath("devices.json"));
        store.remember("10.0.0.9:5555", "HW1");

        const QString legacy = dir.filePath("legacy.json");
        writeFile(legacy, R"({"known_devices":["10.0.0.9:5555"," 10.0.0.8:5555 ",42,"1.2.3:5555",)"
                          R"("10.0.0.7","usb-serial-ABC"]})");
        QCOMPARE(store.importLegacy(legacy), 1);   // only the trimmed 10.0.0.8:5555 is new
        QCOMPARE(store.byEndpoint("10.0.0.8:5555")->id, QStringLiteral("ep:10.0.0.8:5555"));
        QCOMPARE(store.byEndpoint("10.0.0.9:5555")->id, QStringLiteral("HW1"));

        QCOMPARE(store.importLegacy(dir.filePath("missing.json")), 0);
        writeFile(legacy, "{not json");
        QCOMPARE(store.importLegacy(legacy), 0);
        writeFile(legacy, R"({"known_devices":"10.0.0.1:5555"})");
        QCOMPARE(store.importLegacy(legacy), 0);
        QCOMPARE(store.devices().size(), 2);
    }

    void save_is_atomic_no_tmp_left()
    {
        QTemporaryDir dir;
        const QString path = dir.filePath("nested/sub/devices.json");   // directory created on save
        sp::DeviceStore store(path);
        store.remember("10.0.0.2:5555", "HW1");
        QVERIFY(store.save());
        QVERIFY(QFileInfo::exists(path));
        // nothing but the target is left beside it (QSaveFile's temporary has whatever name it picks)
        const QDir parent = QFileInfo(path).dir();
        const auto entries = [&parent] {
            return parent.entryList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot);
        };
        QCOMPARE(entries(), QStringList{"devices.json"});

        // overwriting an existing file works too
        store.remember("10.0.0.3:5555", "HW2");
        QVERIFY(store.save());
        QCOMPARE(entries(), QStringList{"devices.json"});

        const QJsonDocument doc = QJsonDocument::fromJson(readFile(path));
        QVERIFY(doc.isObject());
        QCOMPARE(doc.object().value("devices").toArray().size(), 2);

        sp::DeviceStore reloaded(path);
        QVERIFY(reloaded.load());
        QCOMPARE(reloaded.devices().size(), 2);
    }

    void save_fails_onto_existing_directory_keeps_it()
    {
        // The parent exists (mkpath succeeds) and the target is an existing DIRECTORY: the failure
        // happens inside QSaveFile itself (open or commit), and the directory is left as it was.
        QTemporaryDir dir;
        const QString path = dir.filePath("devices.json");
        QVERIFY(QDir().mkpath(path));
        writeFile(path + "/keep.txt", "keep");
        sp::DeviceStore store(path);
        store.remember("10.0.0.3:5555", "HW2");
        QVERIFY(!store.save());
        QVERIFY(QFileInfo(path).isDir());
        QCOMPARE(readFile(path + "/keep.txt"), QByteArray("keep"));
        QCOMPARE(QDir(dir.path()).entryList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot),
                 QStringList{"devices.json"});   // no temporary left beside it
    }

    void malformed_file_keeps_store()
    {
        QTemporaryDir dir;
        const QString path = dir.filePath("devices.json");
        sp::DeviceStore store(path);
        store.remember("10.0.0.2:5555", "HW1");

        QSignalSpy spy(&store, &sp::DeviceStore::changed);
        for (const QByteArray& bad : {QByteArray("{\"devices\": [ oops"), QByteArray("[1,2,3]"),
                                      QByteArray("{\"devices\": 5}"), QByteArray("")}) {
            writeFile(path, bad);
            QVERIFY2(!store.load(), bad.constData());
            QCOMPARE(store.devices().size(), 1);
            QCOMPARE(store.devices().first().id, QStringLiteral("HW1"));
        }
        QCOMPARE(spy.count(), 0);
    }
};

QTEST_GUILESS_MAIN(DeviceStoreTest)
#include "device_store_test.moc"
