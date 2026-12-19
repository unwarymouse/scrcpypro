#include "sp/SessionOptions.h"
#include "sp/Settings.h"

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

void verifyDefaults(const sp::Settings& s)
{
    QCOMPARE(s.defaultOptions, sp::SessionOptions{});
    QCOMPARE(s.uiFontFamily, QStringLiteral("Consolas"));
    QCOMPARE(s.uiFontSize, 9);
    QCOMPARE(s.uiFontColor, QStringLiteral("#ffffff"));
    QCOMPARE(s.logFontFamily, QStringLiteral("Consolas"));
    QCOMPARE(s.logFontSize, 9);
    QCOMPARE(s.logFontColor, QStringLiteral("#39ff8f"));
    QVERIFY(s.wordWrap);
    QVERIFY(s.forceWirelessAdb);
    QVERIFY(s.restartAdbOnLaunch);
    QVERIFY(s.minimizeToTray);
    QVERIFY(s.adbPathOverride.isEmpty());
    QVERIFY(s.scrcpyPathOverride.isEmpty());
    QVERIFY(s.screenshotDir.isEmpty());
    QVERIFY(s.recordDir.isEmpty());
    QVERIFY(s.windowGeometry.isEmpty());
    QVERIFY(s.splitterState.isEmpty());
    QVERIFY(!s.showStats);
    QVERIFY(!s.dualPane);
    QVERIFY(s.dualLeftId.isEmpty() && s.dualRightId.isEmpty());
}

} // namespace

class SettingsTest : public QObject
{
    Q_OBJECT

private slots:
    void defaults()
    {
        QTemporaryDir dir;
        const QString path = dir.filePath("settings.json");
        sp::Settings s(path);
        verifyDefaults(s);

        QVERIFY(s.load());   // missing file: defaults kept, nothing written
        verifyDefaults(s);
        QVERIFY(!QFileInfo::exists(path));

        QVERIFY(sp::Settings::defaultDir().endsWith(QStringLiteral("scrcpy_pro")));
    }

    void legacy_path_override()
    {
        QTemporaryDir dir;
        const QString legacy = dir.filePath("scrcpy_gui_settings.json");
        sp::Settings::setLegacyPathForTests(legacy);
        QCOMPARE(sp::Settings::legacySettingsPath(), legacy);
        sp::Settings::setLegacyPathForTests({});
        QVERIFY(sp::Settings::legacySettingsPath().isEmpty());
    }

    void roundtrip()
    {
        QTemporaryDir dir;
        const QString path = dir.filePath("nested/settings.json");
        const QByteArray geometry("\x01\xd9\xd0\xcb\x00\x03\x00\x00geo", 11);
        const QByteArray splitter("\x00\xff\x00\x00split", 9);
        {
            sp::Settings s(path);
            s.defaultOptions.bitrateMbps = 4;
            s.uiFontFamily = "Arial";
            s.uiFontSize = 12;
            s.uiFontColor = "#ff0000";
            s.logFontFamily = "Courier New";
            s.logFontSize = 11;
            s.logFontColor = "#00ff00";
            s.wordWrap = false;
            s.forceWirelessAdb = false;
            s.restartAdbOnLaunch = false;
            s.minimizeToTray = false;
            s.adbPathOverride = "C:/tools/adb.exe";
            s.scrcpyPathOverride = "C:/tools/scrcpy.exe";
            s.screenshotDir = "C:/shots";
            s.recordDir = "C:/rec";
            s.windowGeometry = geometry;
            s.splitterState = splitter;
            s.showStats = true;
            s.dualPane = true;
            s.dualLeftId = "2B141FDH2004G3";
            s.dualRightId = "ep:192.168.1.51:5555";
            QVERIFY(s.save());
            QVERIFY(!QFileInfo::exists(path + ".tmp"));
        }
        sp::Settings r(path);
        QSignalSpy spy(&r, &sp::Settings::changed);
        QVERIFY(r.load());
        QCOMPARE(spy.count(), 1);
        QCOMPARE(r.defaultOptions.bitrateMbps, 4);
        QCOMPARE(r.uiFontFamily, QStringLiteral("Arial"));
        QCOMPARE(r.uiFontSize, 12);
        QCOMPARE(r.uiFontColor, QStringLiteral("#ff0000"));
        QCOMPARE(r.logFontFamily, QStringLiteral("Courier New"));
        QCOMPARE(r.logFontSize, 11);
        QCOMPARE(r.logFontColor, QStringLiteral("#00ff00"));
        QVERIFY(!r.wordWrap);
        QVERIFY(!r.forceWirelessAdb);
        QVERIFY(!r.restartAdbOnLaunch);
        QVERIFY(!r.minimizeToTray);
        QCOMPARE(r.adbPathOverride, QStringLiteral("C:/tools/adb.exe"));
        QCOMPARE(r.scrcpyPathOverride, QStringLiteral("C:/tools/scrcpy.exe"));
        QCOMPARE(r.screenshotDir, QStringLiteral("C:/shots"));
        QCOMPARE(r.recordDir, QStringLiteral("C:/rec"));
        QCOMPARE(r.windowGeometry, geometry);
        QCOMPARE(r.splitterState, splitter);
        QVERIFY(r.showStats);
        QVERIFY(r.dualPane);
        QCOMPARE(r.dualLeftId, QStringLiteral("2B141FDH2004G3"));
        QCOMPARE(r.dualRightId, QStringLiteral("ep:192.168.1.51:5555"));
        QCOMPARE(r.toJson().value(QStringLiteral("showStats")), QJsonValue(true));

        sp::Settings fresh(dir.filePath("other.json"));
        fresh.applyJson(r.toJson());
        QCOMPARE(fresh.toJson(), r.toJson());

        // saving over an existing file works and leaves no tmp
        r.uiFontSize = 14;
        QVERIFY(r.save());
        QVERIFY(!QFileInfo::exists(path + ".tmp"));
        sp::Settings again(path);
        QVERIFY(again.load());
        QCOMPARE(again.uiFontSize, 14);
    }

    void unknown_keys_ignored()
    {
        QTemporaryDir dir;
        sp::Settings s(dir.filePath("settings.json"));
        s.applyJson(QJsonObject{
            {"bogus", 1},
            {"known_devices", QJsonArray{"10.0.0.1:5555"}},
            {"uiFontSize", "big"},
            {"logFontSize", 9.5},
            {"ui_font_size", -3},
            {"wordWrap", "yes"},
            {"uiFontFamily", 42},
            {"forceWirelessAdb", 1},
            {"windowGeometry", 5},
            {"splitterState", "!!not base64!!"},
            {"defaultOptions", "not an object"},
            {"showStats", "yes"},
        });
        verifyDefaults(s);

        // a file with unknown keys still loads
        const QString path = dir.filePath("extra.json");
        writeFile(path, R"({"future_key":{"a":1},"uiFontSize":10})");
        sp::Settings f(path);
        QVERIFY(f.load());
        QCOMPARE(f.uiFontSize, 10);

        // sparse defaultOptions only changes what it names
        s.applyJson(QJsonObject{{"defaultOptions", QJsonObject{{"bitrateMbps", 3}}}});
        sp::SessionOptions expected;
        expected.bitrateMbps = 3;
        QCOMPARE(s.defaultOptions, expected);
    }

    void legacy_font_keys_import()
    {
        QTemporaryDir dir;
        const QByteArray geometry("\x01\xd9\xd0\xcb\x00\x03legacy-geometry", 21);
        const QString path = dir.filePath("scrcpy_gui_settings.json");
        QJsonObject legacy{
            {"ui_font_family", "Arial"},
            {"ui_font_size", 12},
            {"ui_font_color", "#FF0000"},
            {"log_font_family", "Courier New"},
            {"log_font_size", 10},
            {"log_font_color", "#00FF00"},
            {"word_wrap", false},
            {"force_wireless_adb", false},
            {"known_devices", QJsonArray{"192.168.1.190:5555"}},
            {"window_geometry", QString::fromLatin1(geometry.toBase64())},
        };
        writeFile(path, QJsonDocument(legacy).toJson());
        const QByteArray before = [&] {
            QFile f(path);
            return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
        }();

        sp::Settings s(dir.filePath("settings.json"));
        s.applyJson(legacy);
        QCOMPARE(s.uiFontFamily, QStringLiteral("Arial"));
        QCOMPARE(s.uiFontSize, 12);
        QCOMPARE(s.uiFontColor, QStringLiteral("#FF0000"));
        QCOMPARE(s.logFontFamily, QStringLiteral("Courier New"));
        QCOMPARE(s.logFontSize, 10);
        QCOMPARE(s.logFontColor, QStringLiteral("#00FF00"));
        QVERIFY(!s.wordWrap);
        QVERIFY(!s.forceWirelessAdb);
        QCOMPARE(s.windowGeometry, geometry);
        QVERIFY(s.restartAdbOnLaunch);   // keys the legacy app never had keep their defaults

        // loading the legacy file directly works the same and never rewrites it
        sp::Settings direct(path);
        QVERIFY(direct.load());
        QCOMPARE(direct.uiFontFamily, QStringLiteral("Arial"));
        QCOMPARE(direct.logFontSize, 10);
        QCOMPARE(direct.windowGeometry, geometry);
        QFile f(path);
        QVERIFY(f.open(QIODevice::ReadOnly));
        QCOMPARE(f.readAll(), before);

        // camelCase wins when both spellings are present
        sp::Settings both(dir.filePath("both.json"));
        both.applyJson(QJsonObject{{"uiFontFamily", "Segoe UI"}, {"ui_font_family", "Arial"}});
        QCOMPARE(both.uiFontFamily, QStringLiteral("Segoe UI"));
    }

    void malformed_file_keeps_settings()
    {
        QTemporaryDir dir;
        const QString path = dir.filePath("settings.json");
        sp::Settings s(path);
        s.uiFontSize = 13;
        QSignalSpy spy(&s, &sp::Settings::changed);
        for (const QByteArray& bad : {QByteArray("{\"uiFontSize\": 20"), QByteArray("[1]"), QByteArray("")}) {
            writeFile(path, bad);
            QVERIFY2(!s.load(), bad.constData());
            QCOMPARE(s.uiFontSize, 13);
        }
        QCOMPARE(spy.count(), 0);
    }
};

QTEST_GUILESS_MAIN(SettingsTest)
#include "settings_test.moc"
