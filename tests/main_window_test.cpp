#include "sp/DeviceStore.h"
#include "sp/Settings.h"
#include "sp/adb/AdbClient.h"
#include "sp/ui/AppController.h"
#include "sp/ui/ConsoleWidget.h"
#include "sp/ui/DeviceRow.h"
#include "sp/ui/MainWindow.h"
#include "sp/ui/Sidebar.h"
#include "sp/ui/Theme.h"

#include <QApplication>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QSignalSpy>
#include <QTabBar>
#include <QTabWidget>
#include <QTemporaryDir>
#include <QtTest>

#include <memory>

using sp::ui::AppController;
using sp::ui::DeviceRow;
using sp::ui::MainWindow;

namespace {

const QString kFakeAdb = QStringLiteral(TESTS_DIR "/fake_adb.py");
const QString kFakeScrcpy = QStringLiteral(TESTS_DIR "/fake_scrcpy_bin.py");
const QString kPixelSerial = QStringLiteral("2B141FDH2004G3");
const QString kPixelEndpoint = QStringLiteral("192.168.1.190:5555");

// The offscreen QPA leaves some QPlatformWindow hooks at their defaults ("This plugin does not
// support raise()" and similar). That is the test platform talking, not the code under test.
QtMessageHandler g_prevHandler = nullptr;

void filteringHandler(QtMsgType type, const QMessageLogContext& ctx, const QString& msg)
{
    if (QGuiApplication::platformName() == QLatin1String("offscreen")
        && msg.startsWith(QLatin1String("This plugin does not support ")))
        return;
    if (g_prevHandler)
        g_prevHandler(type, ctx, msg);
}

QList<DeviceRow*> rows(AppController& c)
{
    return c.window()->sidebar()->findChildren<DeviceRow*>();
}

QString consoleText(AppController& c)
{
    return c.window()->console()->plainText();
}

// A controller on a temp config dir that talks to fake_adb.py.
struct Rig {
    explicit Rig(const QString& dir)
        : controller(std::make_unique<AppController>(dir))
    {
        controller->setAdbClient(&adb);
    }

    // startup() and wait for the first Detect pass to land in the sidebar.
    bool startAndDetect()
    {
        QSignalSpy detected(controller.get(), &AppController::detectFinished);
        controller->startup();
        return detected.wait(10000);
    }

    sp::AdbClient adb{QStringLiteral("python"), {kFakeAdb}};
    std::unique_ptr<AppController> controller;
};

} // namespace

class MainWindowTest : public QObject {
    Q_OBJECT

private slots:
    void initTestCase()
    {
        g_prevHandler = qInstallMessageHandler(&filteringHandler);
        qApp->setStyleSheet(sp::ui::theme::stylesheet());
    }
    void cleanupTestCase() { qInstallMessageHandler(g_prevHandler); }
    void init()
    {
        QTest::failOnWarning(QRegularExpression(QStringLiteral(".*")));
        sp::Settings::setLegacyPathForTests(QString());   // never the real launcher's file
        qunsetenv("FAKE_SCRCPY_EXIT");
    }
    void cleanup() { qunsetenv("FAKE_SCRCPY_EXIT"); }

    void startup_populates_rows_from_fake_adb()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        Rig rig(dir.path());
        QVERIFY(rig.startAndDetect());
        AppController& c = *rig.controller;

        QVERIFY(c.window()->isVisible());
        const QString log = consoleText(c);
        QVERIFY2(log.contains(QStringLiteral("Using adb: python")), qPrintable(log));
        QVERIFY2(log.contains(QStringLiteral("Using scrcpy: ")), qPrintable(log));
        QVERIFY2(log.contains(QStringLiteral("Restarting ADB server")), qPrintable(log));
        QVERIFY2(log.contains(QStringLiteral("Detect finished: 1 online")), qPrintable(log));

        const QList<DeviceRow*> r = rows(c);
        QCOMPARE(r.size(), 1);
        const sp::ui::SidebarDevice& d = r.first()->device();
        QCOMPARE(d.title, QStringLiteral("Pixel 8 Pro"));
        QVERIFY2(d.subtitle.contains(kPixelEndpoint), qPrintable(d.subtitle));
        QVERIFY(d.online);
        QVERIFY(!d.connected);
        QCOMPARE(d.id, kPixelSerial);
        QCOMPARE(d.serialOrEndpoint, kPixelEndpoint);

        // Discovery remembered the device and the controller saved the store.
        sp::DeviceStore saved(dir.filePath(QStringLiteral("devices.json")));
        QVERIFY(saved.load());
        QVERIFY(saved.byId(kPixelSerial).has_value());
        QCOMPARE(c.window()->windowTitle(), QStringLiteral("scrcpy pro"));
    }

    void legacy_import_once()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString legacy = dir.filePath(QStringLiteral("legacy_settings.json"));
        {
            QFile f(legacy);
            QVERIFY(f.open(QIODevice::WriteOnly));
            const QJsonObject root{{QStringLiteral("known_devices"), QJsonArray{QStringLiteral("10.0.0.7:5555")}}};
            f.write(QJsonDocument(root).toJson());
        }
        sp::Settings::setLegacyPathForTests(legacy);
        const QString config = dir.filePath(QStringLiteral("config"));

        {
            Rig first(config);
            QVERIFY(first.startAndDetect());
            const QString log = consoleText(*first.controller);
            QVERIFY2(log.contains(QStringLiteral("Imported 1 known device(s)")), qPrintable(log));
            QVERIFY(first.controller->store()->byEndpoint(QStringLiteral("10.0.0.7:5555")).has_value());
            QCOMPARE(first.controller->store()->devices().size(), 2);   // imported + discovered Pixel
            QCOMPARE(rows(*first.controller).size(), 2);
        }
        {
            Rig second(config);
            QVERIFY(second.startAndDetect());
            const QString log = consoleText(*second.controller);
            QVERIFY2(!log.contains(QStringLiteral("Imported")), qPrintable(log));
            QCOMPARE(second.controller->store()->devices().size(), 2);

            // The imported endpoint never answered `devices -l`: an offline row.
            int offline = 0;
            for (DeviceRow* row : rows(*second.controller)) {
                if (row->device().serialOrEndpoint == QLatin1String("10.0.0.7:5555")) {
                    QVERIFY(!row->device().online);
                    ++offline;
                }
            }
            QCOMPARE(offline, 1);
        }
    }

    void connect_external_runs_fake_binary_and_logs()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        Rig rig(dir.path());
        AppController& c = *rig.controller;
        c.settings()->scrcpyPathOverride = QStringLiteral("python");
        c.setExternalPrefixArgsForTests({kFakeScrcpy});
        QVERIFY(rig.startAndDetect());

        const int tabsBefore = c.window()->tabs()->count();
        c.connectTo(kPixelSerial, true);

        QTRY_VERIFY_WITH_TIMEOUT(consoleText(c).contains(QStringLiteral("INFO: Renderer: fake")), 8000);
        const QString log = consoleText(c);
        QVERIFY2(log.contains(QStringLiteral("$ scrcpy --tcpip=192.168.1.190:5555")), qPrintable(log));
        QVERIFY2(!log.contains(QStringLiteral("$ python")), qPrintable(log));
        QVERIFY(log.contains(QStringLiteral("scrcpy 3.3.4 (fake)")));
        QVERIFY(log.contains(QStringLiteral("INFO: args: --tcpip=192.168.1.190:5555")));
        QVERIFY2(log.contains(QStringLiteral("Google · Pixel 8 Pro · Android 16 · \U0001F50B 87%")), qPrintable(log));
        QCOMPARE(c.window()->tabs()->count(), tabsBefore);
        QTRY_COMPARE_WITH_TIMEOUT(c.window()->windowTitle(), QStringLiteral("scrcpy pro — 192.168.1.190"), 5000);
        QVERIFY(c.hasSession(kPixelEndpoint));
        QTRY_VERIFY_WITH_TIMEOUT(rows(c).size() == 1 && rows(c).first()->device().connected, 5000);

        // A second connect to the same device is refused.
        c.connectTo(kPixelSerial, true);
        QVERIFY(consoleText(c).contains(QStringLiteral("Already connected to 192.168.1.190:5555")));

        // A user stop ends the session (exit code 0: no reconnect).
        c.disconnectSession(kPixelEndpoint);
        QTRY_VERIFY_WITH_TIMEOUT(!c.hasSession(kPixelEndpoint), 8000);
        QCOMPARE(c.window()->windowTitle(), QStringLiteral("scrcpy pro"));
        QVERIFY(!consoleText(c).contains(QStringLiteral("reconnecting")));
        QTRY_VERIFY_WITH_TIMEOUT(rows(c).size() == 1 && !rows(c).first()->device().connected, 5000);
    }

    void external_reconnects_then_gives_up()
    {
        qputenv("FAKE_SCRCPY_EXIT", "3");   // the fake binary prints its lines and exits 3
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        Rig rig(dir.path());
        AppController& c = *rig.controller;
        c.settings()->scrcpyPathOverride = QStringLiteral("python");
        c.settings()->restartAdbOnLaunch = false;
        c.setExternalPrefixArgsForTests({kFakeScrcpy});
        QVERIFY(rig.startAndDetect());
        QVERIFY(!consoleText(c).contains(QStringLiteral("Restarting ADB server")));

        c.connectTo(kPixelEndpoint, true);
        QTRY_VERIFY_WITH_TIMEOUT(consoleText(c).contains(QStringLiteral("gave up after 3 attempt(s)")), 13000);
        const QString log = consoleText(c);
        QCOMPARE(log.count(QStringLiteral("scrcpy exited (code 3)")), 4);
        QVERIFY(log.contains(QStringLiteral("reconnecting (attempt 1/3)")));
        QVERIFY(log.contains(QStringLiteral("reconnecting (attempt 3/3)")));
        QTRY_VERIFY_WITH_TIMEOUT(!c.hasSession(kPixelEndpoint), 3000);
        QCOMPARE(c.window()->windowTitle(), QStringLiteral("scrcpy pro"));
    }

    void screenshot_saves_binary_png()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        Rig rig(dir.path());
        AppController& c = *rig.controller;
        c.settings()->restartAdbOnLaunch = false;
        QVERIFY(rig.startAndDetect());

        // fake_adb's screencap: the PNG signature + every byte value (CR/LF included) four times.
        QByteArray expected("\x89PNG\r\n\x1a\n", 8);
        for (int i = 0; i < 4; ++i)
            for (int b = 0; b < 256; ++b)
                expected.append(char(b));

        const QString path = dir.filePath(QStringLiteral("shot.png"));
        c.saveAdbScreenshot(kPixelSerial, path);   // a store id resolves to the device's serial
        QTRY_VERIFY_WITH_TIMEOUT(consoleText(c).contains(QStringLiteral("Screenshot saved")), 8000);
        QFile f(path);
        QVERIFY(f.open(QIODevice::ReadOnly));
        QCOMPARE(f.readAll(), expected);
    }

    void forget_device_saves_store()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        Rig rig(dir.path());
        AppController& c = *rig.controller;
        c.settings()->restartAdbOnLaunch = false;
        QVERIFY(rig.startAndDetect());
        QVERIFY(c.store()->byId(kPixelSerial).has_value());

        c.forgetDevice(kPixelSerial);
        QVERIFY(!c.store()->byId(kPixelSerial).has_value());
        sp::DeviceStore saved(dir.filePath(QStringLiteral("devices.json")));
        QVERIFY(saved.load());
        QVERIFY(saved.devices().isEmpty());
        QVERIFY(consoleText(c).contains(QStringLiteral("Forgot Pixel 8 Pro")));

        // Still online, so it stays listed, now keyed by its adb serial.
        const QList<DeviceRow*> r = rows(c);
        QCOMPARE(r.size(), 1);
        QCOMPARE(r.first()->device().id, kPixelEndpoint);
        QVERIFY(r.first()->device().online);
    }

    void close_saves_geometry()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        {
            AppController c(dir.path());
            QSignalSpy done(&c, &AppController::shutdownFinished);
            c.window()->resize(760, 540);   // fits the offscreen 800x600 screen (restoreGeometry keeps windows on it)
            c.window()->show();
            QVERIFY(QTest::qWaitForWindowExposed(c.window()));
            QVERIFY(c.window()->close());
            QCOMPARE(done.count(), 1);   // nothing running: shutdown finishes at once
        }
        sp::Settings saved(dir.filePath(QStringLiteral("settings.json")));
        QVERIFY(saved.load());
        QVERIFY(!saved.windowGeometry.isEmpty());
        QVERIFY(!saved.splitterState.isEmpty());

        AppController again(dir.path());
        QCOMPARE(again.window()->size(), QSize(760, 540));
    }

    void console_tab_not_closable()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        AppController c(dir.path());
        MainWindow* w = c.window();
        QTabWidget* tabs = w->tabs();
        QCOMPARE(tabs->count(), 1);
        QCOMPARE(tabs->widget(0), static_cast<QWidget*>(w->console()));
        QCOMPARE(tabs->tabText(0), QStringLiteral("Console"));
        QVERIFY(tabs->tabsClosable());
        QCOMPARE(tabs->tabBar()->tabButton(0, QTabBar::RightSide), nullptr);

        QSignalSpy closeSpy(w, &MainWindow::tabCloseRequested);
        const int index = w->addSessionTab(new QWidget, QStringLiteral("Pixel"), QColor(Qt::red));
        QCOMPARE(index, 1);
        QVERIFY(tabs->tabBar()->tabButton(1, QTabBar::RightSide) != nullptr);
        emit tabs->tabCloseRequested(0);
        QCOMPARE(closeSpy.count(), 0);
        emit tabs->tabCloseRequested(1);
        QCOMPARE(closeSpy.count(), 1);
        QCOMPARE(closeSpy.at(0).at(0).toInt(), 1);
    }

    void title_and_status()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        AppController c(dir.path());
        MainWindow* w = c.window();
        QCOMPARE(w->windowTitle(), QStringLiteral("scrcpy pro"));
        w->setTitleForSessions(1, QStringLiteral("10.0.0.7"));
        QCOMPARE(w->windowTitle(), QStringLiteral("scrcpy pro — 10.0.0.7"));
        w->setTitleForSessions(3, QString());
        QCOMPARE(w->windowTitle(), QStringLiteral("scrcpy pro — 3 devices"));
        w->setTitleForSessions(0, QString());
        QCOMPARE(w->windowTitle(), QStringLiteral("scrcpy pro"));

        w->setStatus(QStringLiteral("connected → 10.0.0.7"), QColor(sp::ui::theme::kAccent));
        QCOMPARE(w->findChild<QLabel*>(QStringLiteral("statusLabel"))->text(), QStringLiteral("connected → 10.0.0.7"));
        QCOMPARE(w->findChild<QLabel*>(QStringLiteral("statusBarLabel"))->text(), QStringLiteral("connected → 10.0.0.7"));
        QVERIFY(w->findChild<QLabel*>(QStringLiteral("statusDot"))->styleSheet().contains(
            QLatin1String(sp::ui::theme::kAccent)));
    }
};

QTEST_MAIN(MainWindowTest)
#include "main_window_test.moc"
