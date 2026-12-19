#include "sp/DeviceStore.h"
#include "sp/Settings.h"
#include "sp/adb/AdbClient.h"
#include "sp/ui/AppController.h"
#include "sp/ui/ConsoleWidget.h"
#include "sp/ui/DeviceDirectory.h"
#include "sp/ui/DeviceRow.h"
#include "sp/ui/MainWindow.h"
#include "sp/ui/SettingsDialog.h"
#include "sp/ui/Sidebar.h"
#include "sp/ui/Theme.h"

#include <QApplication>
#include <QElapsedTimer>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QInputDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QMouseEvent>
#include <QProcess>
#include <QPushButton>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QTabBar>
#include <QTabWidget>
#include <QTemporaryDir>
#include <QTextEdit>
#include <QtTest>

#include <algorithm>
#include <memory>

using sp::ui::AppController;
using sp::ui::DeviceRow;
using sp::ui::MainWindow;

namespace {

const QString kFakeAdb = QStringLiteral(TESTS_DIR "/fake_adb.py");
const QString kFakeScrcpy = QStringLiteral(TESTS_DIR "/fake_scrcpy_bin.py");
const QString kPixelSerial = QStringLiteral("2B141FDH2004G3");
const QString kPixelEndpoint = QStringLiteral("192.168.1.190:5555");
constexpr int kReconnectWindowMs = 2500;   // longer than the controller's 2 s reconnect delay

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

// A live Toast whose labels contain `text`.
bool toastShown(const QString& text)
{
    for (QWidget* w : QApplication::topLevelWidgets()) {
        if (!w->inherits("sp::ui::Toast") || !w->isVisible())
            continue;
        for (const QLabel* l : w->findChildren<QLabel*>())
            if (l->text().contains(text))
                return true;
    }
    return false;
}

QByteArray fileBytes(const QString& path)
{
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
}

void sendMouse(QWidget* w, QEvent::Type type, Qt::MouseButton button, Qt::MouseButtons buttons, QPoint pos)
{
    QMouseEvent e(type, QPointF(pos), QPointF(w->mapToGlobal(pos)), button, buttons, Qt::NoModifier);
    QCoreApplication::sendEvent(w, &e);   // through the tab bar's event filters, like a real drag
}

// Drags tab `from` of `bar` horizontally to x = `toX` in small steps, then releases there.
void dragTab(QTabBar* bar, int from, int toX)
{
    QPoint p = bar->tabRect(from).center();
    sendMouse(bar, QEvent::MouseButtonPress, Qt::LeftButton, Qt::LeftButton, p);
    const int step = toX < p.x() ? -3 : 3;
    while ((step < 0 && p.x() > toX) || (step > 0 && p.x() < toX)) {
        p.rx() += step;
        sendMouse(bar, QEvent::MouseMove, Qt::NoButton, Qt::LeftButton, p);
    }
    sendMouse(bar, QEvent::MouseButtonRelease, Qt::LeftButton, Qt::NoButton, p);
    QTest::qWait(400);   // the tab's slide-into-place animation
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

    sp::AdbClient adb{QStringLiteral(TESTS_PYTHON), {kFakeAdb}};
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
        qunsetenv("FAKE_SCRCPY_IGNORE_TERM");
    }
    void cleanup()
    {
        qunsetenv("FAKE_SCRCPY_EXIT");
        qunsetenv("FAKE_SCRCPY_IGNORE_TERM");
    }

    void startup_populates_rows_from_fake_adb()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        Rig rig(dir.path());
        QVERIFY(rig.startAndDetect());
        AppController& c = *rig.controller;

        QVERIFY(c.window()->isVisible());
        const QString log = consoleText(c);
        QVERIFY2(log.contains(QStringLiteral("Using adb: ") + QDir::toNativeSeparators(QStringLiteral(TESTS_PYTHON))),
                 qPrintable(log));
        QVERIFY2(log.contains(QStringLiteral("Using scrcpy: ")), qPrintable(log));
        QVERIFY2(log.contains(QStringLiteral("In-app decoders: h264 available, h265 available")), qPrintable(log));
        QVERIFY2(log.contains(QStringLiteral("Restarting ADB server")), qPrintable(log));
        QVERIFY2(log.contains(QStringLiteral("Detect finished: 1 online")), qPrintable(log));

        const QList<DeviceRow*> r = rows(c);
        QCOMPARE(r.size(), 1);
        const sp::ui::SidebarDevice& d = r.first()->device();
        QCOMPARE(d.title, QStringLiteral("Pixel 8 Pro"));
        QVERIFY2(d.subtitle.contains(kPixelEndpoint), qPrintable(d.subtitle));
        QVERIFY(d.online);
        QVERIFY(!d.connected);
        QCOMPARE(d.id, kPixelEndpoint);   // not remembered: keyed by its adb serial
        QCOMPARE(d.serialOrEndpoint, kPixelEndpoint);

        // Detect lists new devices but does not remember them (that happens on Connect).
        QVERIFY(c.store()->devices().isEmpty());
        sp::DeviceStore saved(dir.filePath(QStringLiteral("devices.json")));
        QVERIFY(saved.load());
        QVERIFY(saved.devices().isEmpty());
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
            QCOMPARE(first.controller->store()->devices().size(), 1);   // the Pixel is listed, not remembered
            QCOMPARE(rows(*first.controller).size(), 2);
        }
        {
            Rig second(config);
            QVERIFY(second.startAndDetect());
            const QString log = consoleText(*second.controller);
            QVERIFY2(!log.contains(QStringLiteral("Imported")), qPrintable(log));
            QCOMPARE(second.controller->store()->devices().size(), 1);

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
        c.settings()->scrcpyPathOverride = QStringLiteral(TESTS_PYTHON);
        c.setExternalPrefixArgsForTests({kFakeScrcpy});
        QVERIFY(rig.startAndDetect());
        QVERIFY(c.store()->devices().isEmpty());

        // The fake ignores WM_CLOSE: the user stop must kill it (exit -1), which still must not
        // trigger a reconnect.
        qputenv("FAKE_SCRCPY_IGNORE_TERM", "1");
        const int tabsBefore = c.window()->tabs()->count();
        c.connectTo(kPixelEndpoint, true);

        QTRY_VERIFY_WITH_TIMEOUT(consoleText(c).contains(QStringLiteral("INFO: Renderer: fake")), 8000);
        const QString log = consoleText(c);
        QVERIFY2(log.contains(QStringLiteral("$ scrcpy --tcpip=192.168.1.190:5555")), qPrintable(log));
        QVERIFY2(!log.contains(QStringLiteral("$ python")), qPrintable(log));
        QVERIFY(log.contains(QStringLiteral("scrcpy 3.3.4 (fake)")));
        QVERIFY(log.contains(QStringLiteral("INFO: args: --tcpip=192.168.1.190:5555")));
        // scrcpy uses our adb (env ADB), not whatever is first on PATH: here the fake's interpreter.
        const QString adbExe = QDir::toNativeSeparators(QFileInfo(QStringLiteral(TESTS_PYTHON)).absoluteFilePath());
        QVERIFY(!adbExe.isEmpty());
        QTRY_VERIFY2_WITH_TIMEOUT(consoleText(c).contains(QStringLiteral("INFO: ADB=") + adbExe), qPrintable(consoleText(c)), 5000);
        QVERIFY2(log.contains(QStringLiteral("Google · Pixel 8 Pro · Android 16 · \U0001F50B 87%")), qPrintable(log));
        QCOMPARE(c.window()->tabs()->count(), tabsBefore);
        QTRY_COMPARE_WITH_TIMEOUT(c.window()->windowTitle(), QStringLiteral("scrcpy pro — 192.168.1.190"), 5000);
        QVERIFY(c.hasSession(kPixelEndpoint));

        // Connecting remembered the new device (hw serial from Detect) and saved the store.
        QTRY_VERIFY_WITH_TIMEOUT(c.store()->byId(kPixelSerial).has_value(), 5000);
        QVERIFY(consoleText(c).contains(QStringLiteral("Saved 192.168.1.190:5555 for auto-connect")));
        sp::DeviceStore saved(dir.filePath(QStringLiteral("devices.json")));
        QVERIFY(saved.load());
        QVERIFY(saved.byId(kPixelSerial).has_value());
        QTRY_VERIFY_WITH_TIMEOUT(rows(c).size() == 1 && rows(c).first()->device().connected, 5000);
        QCOMPARE(rows(c).first()->device().id, kPixelSerial);

        // A second connect to the same device is refused.
        c.connectTo(kPixelSerial, true);
        QVERIFY(consoleText(c).contains(QStringLiteral("Already connected to 192.168.1.190:5555")));

        // The device menu's "Disconnect" stops the session; the kill gives -1, still no reconnect.
        emit c.window()->sidebar()->deviceAction(kPixelSerial, QStringLiteral("disconnect"));
        QTRY_VERIFY_WITH_TIMEOUT(!c.hasSession(kPixelEndpoint), 8000);
        QVERIFY2(consoleText(c).contains(QStringLiteral("scrcpy exited (code -1)")), qPrintable(consoleText(c)));
        QCOMPARE(c.window()->windowTitle(), QStringLiteral("scrcpy pro"));
        QTest::qWait(kReconnectWindowMs);   // longer than the 2 s reconnect delay
        QVERIFY(!consoleText(c).contains(QStringLiteral("reconnecting")));
        QVERIFY(!c.hasSession(kPixelEndpoint));
        QTRY_VERIFY_WITH_TIMEOUT(rows(c).size() == 1 && !rows(c).first()->device().connected, 5000);
    }

    void external_reconnects_then_gives_up()
    {
        qputenv("FAKE_SCRCPY_EXIT", "3");   // the fake binary prints its lines and exits 3
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        Rig rig(dir.path());
        AppController& c = *rig.controller;
        c.settings()->scrcpyPathOverride = QStringLiteral(TESTS_PYTHON);
        c.settings()->restartAdbOnLaunch = false;
        c.setExternalPrefixArgsForTests({kFakeScrcpy});
        QVERIFY(rig.startAndDetect());
        QVERIFY(!consoleText(c).contains(QStringLiteral("Restarting ADB server")));

        // Record to a file chosen up front; each reconnect writes <name>-reconnectN.<ext>.
        const QString record = dir.filePath(QStringLiteral("rec.mkv"));
        c.setRecordPathPicker([record](const QString&) { return record; });
        sp::SessionOptions options = c.window()->sidebar()->options();
        options.recordEnabled = true;
        c.window()->sidebar()->setOptions(options);

        c.connectTo(kPixelEndpoint, true);
        QTRY_VERIFY_WITH_TIMEOUT(consoleText(c).contains(QStringLiteral("gave up after 3 attempt(s)")), 13000);
        const QString log = consoleText(c);
        QCOMPARE(log.count(QStringLiteral("scrcpy exited (code 3)")), 4);
        QVERIFY(log.contains(QStringLiteral("reconnecting (attempt 1/3)")));
        QVERIFY(log.contains(QStringLiteral("reconnecting (attempt 3/3)")));
        QVERIFY2(log.contains(QStringLiteral("--record=") + record), qPrintable(log));
        const QString reconnect1 = dir.filePath(QStringLiteral("rec-reconnect1.mkv"));
        QVERIFY2(log.contains(QStringLiteral("Recording (reconnect #1) → ") + QDir::toNativeSeparators(reconnect1)),
                 qPrintable(log));
        QVERIFY2(log.contains(QStringLiteral("--record=") + reconnect1), qPrintable(log));
        QVERIFY(log.contains(QStringLiteral("--record=") + dir.filePath(QStringLiteral("rec-reconnect3.mkv"))));
        QTRY_VERIFY_WITH_TIMEOUT(!c.hasSession(kPixelEndpoint), 3000);
        QCOMPARE(c.window()->windowTitle(), QStringLiteral("scrcpy pro"));
    }

    void usb_session_never_reconnects()
    {
        qputenv("FAKE_SCRCPY_EXIT", "3");   // a non-zero exit, but the device is not wireless
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        Rig rig(dir.path());
        AppController& c = *rig.controller;
        c.settings()->scrcpyPathOverride = QStringLiteral(TESTS_PYTHON);
        c.settings()->restartAdbOnLaunch = false;
        c.settings()->forceWirelessAdb = false;   // else a USB serial launches as plain --tcpip
        c.window()->sidebar()->setForceWireless(false);
        c.setExternalPrefixArgsForTests({kFakeScrcpy});
        QVERIFY(rig.startAndDetect());

        const QString usb = QStringLiteral("R5CT1234USB");
        c.connectTo(usb, true);
        QTRY_VERIFY_WITH_TIMEOUT(consoleText(c).contains(QStringLiteral("scrcpy exited (code 3)")), 8000);
        QTRY_VERIFY_WITH_TIMEOUT(!c.hasSession(usb), 3000);
        QTest::qWait(kReconnectWindowMs);
        const QString log = consoleText(c);
        QVERIFY2(log.contains(QStringLiteral("$ scrcpy --serial R5CT1234USB")), qPrintable(log));
        QVERIFY(!log.contains(QStringLiteral("adb connect R5CT1234USB")));   // no adb connect for USB
        QCOMPARE(log.count(QStringLiteral("scrcpy exited (code 3)")), 1);
        QVERIFY(!log.contains(QStringLiteral("reconnecting")));
        QVERIFY(!c.hasSession(usb));
    }

    void close_with_live_session_shuts_down()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        Rig rig(dir.path());
        AppController& c = *rig.controller;
        c.settings()->scrcpyPathOverride = QStringLiteral(TESTS_PYTHON);
        c.settings()->restartAdbOnLaunch = false;
        c.setExternalPrefixArgsForTests({kFakeScrcpy});
        QVERIFY(rig.startAndDetect());

        c.connectTo(kPixelEndpoint, true);
        QTRY_VERIFY_WITH_TIMEOUT(consoleText(c).contains(QStringLiteral("INFO: Renderer: fake")), 8000);
        QVERIFY(c.hasSession(kPixelEndpoint));

        QSignalSpy done(&c, &AppController::shutdownFinished);
        QVERIFY(c.window()->close());
        QVERIFY(done.wait(4000));
        QCOMPARE(done.count(), 1);
        QVERIFY(!c.hasSession(kPixelEndpoint));
        QVERIFY(!consoleText(c).contains(QStringLiteral("reconnecting")));
        sp::Settings saved(dir.filePath(QStringLiteral("settings.json")));
        QVERIFY(saved.load());
        QVERIFY(!saved.windowGeometry.isEmpty());
    }

    void f5_detects_with_focus_in_console()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        Rig rig(dir.path());
        AppController& c = *rig.controller;
        c.settings()->restartAdbOnLaunch = false;
        QVERIFY(rig.startAndDetect());

        MainWindow* w = c.window();
        w->activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(w));
        auto* edit = w->console()->findChild<QTextEdit*>();
        QVERIFY(edit);
        edit->setFocus();
        QTRY_COMPARE(QApplication::focusWidget(), static_cast<QWidget*>(edit));

        QSignalSpy detectSpy(w->sidebar(), &sp::ui::Sidebar::detectRequested);
        QSignalSpy finished(&c, &AppController::detectFinished);
        QTest::keyClick(edit, Qt::Key_F5);
        QCOMPARE(detectSpy.count(), 1);
        QVERIFY(finished.wait(10000));   // a real scan ran
    }

    void screenshot_saves_binary_png_data()
    {
        QTest::addColumn<QByteArray>("scenario");
        QTest::newRow("plain") << QByteArray();
        QTest::newRow("warning line first") << QByteArray("multidisplay");
    }

    void screenshot_saves_binary_png()
    {
        QFETCH(QByteArray, scenario);
        if (!scenario.isEmpty())
            qputenv("FAKE_ADB_SCENARIO", scenario);
        auto unset = qScopeGuard([] { qunsetenv("FAKE_ADB_SCENARIO"); });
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
        expected.append(QByteArray("\0\0\0\0IEND\xAE\x42\x60\x82", 12));

        const QString path = dir.filePath(QStringLiteral("shot.png"));
        c.saveAdbScreenshot(kPixelEndpoint, path);
        QTRY_VERIFY_WITH_TIMEOUT(consoleText(c).contains(QStringLiteral("Screenshot saved")), 8000);
        QFile f(path);
        QVERIFY(f.open(QIODevice::ReadOnly));
        QCOMPARE(f.readAll(), expected);
    }

    void cut_off_screenshot_is_an_error()
    {
        qputenv("FAKE_ADB_SCENARIO", "cutscreencap");
        auto unset = qScopeGuard([] { qunsetenv("FAKE_ADB_SCENARIO"); });
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        Rig rig(dir.path());
        AppController& c = *rig.controller;
        c.settings()->restartAdbOnLaunch = false;
        QVERIFY(rig.startAndDetect());
        const QString path = dir.filePath(QStringLiteral("shot.png"));
        c.saveAdbScreenshot(kPixelEndpoint, path);
        QTRY_VERIFY_WITH_TIMEOUT(consoleText(c).contains(QStringLiteral("incomplete image")), 8000);
        QVERIFY(!QFile::exists(path));
    }

    void screencap_in_flight_is_reaped_on_destruction()
    {
        qputenv("FAKE_ADB_SCENARIO", "slowscreencap");   // screencap sleeps 10 s
        auto unset = qScopeGuard([] { qunsetenv("FAKE_ADB_SCENARIO"); });
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        Rig rig(dir.path());
        AppController& c = *rig.controller;
        c.settings()->restartAdbOnLaunch = false;
        QVERIFY(rig.startAndDetect());

        c.saveAdbScreenshot(kPixelEndpoint, dir.filePath(QStringLiteral("shot.png")));
        const auto screencapRunning = [&c] {
            const QList<QProcess*> procs = c.findChildren<QProcess*>();   // the screencap is a child of the controller's AdbTasks
            return std::any_of(procs.cbegin(), procs.cend(), [](QProcess* p) { return p->state() == QProcess::Running; });
        };
        QTRY_VERIFY_WITH_TIMEOUT(screencapRunning(), 5000);
        QElapsedTimer t;
        t.start();
        rig.controller.reset();   // "Destroyed while process is still running" would fail (failOnWarning)
        QVERIFY2(t.elapsed() < 3000, qPrintable(QString::number(t.elapsed())));
    }

    // "Disconnect ADB" / "Switch USB → Wi-Fi" ask for a Detect once adb is done. A pass that is
    // already running listed the devices before that: the request runs another pass after it.
    void detect_requested_during_a_pass_runs_after_it()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        Rig rig(dir.path());
        AppController& c = *rig.controller;
        c.settings()->restartAdbOnLaunch = false;
        QVERIFY(rig.startAndDetect());

        // An auto-connect endpoint that never answers keeps the next pass busy for its connect timeout.
        c.store()->remember(QStringLiteral("10.0.0.7:5555"));
        qputenv("FAKE_ADB_SCENARIO", "offline");
        auto unset = qScopeGuard([] { qunsetenv("FAKE_ADB_SCENARIO"); });
        QSignalSpy detected(&c, &AppController::detectFinished);
        c.detect();
        emit c.window()->sidebar()->deviceAction(kPixelEndpoint, QStringLiteral("disconnectAdb"));
        QTRY_VERIFY2_WITH_TIMEOUT(consoleText(c).contains(QStringLiteral("→ disconnected ") + kPixelEndpoint),
                                  qPrintable(consoleText(c)), 5000);
        QCOMPARE(detected.size(), 0);   // the pass is still running
        QTRY_COMPARE_WITH_TIMEOUT(detected.size(), 2, 20000);   // that pass, then the requested one
        QVERIFY(!detected.wait(1500));                           // and only one more
    }

    // Startup with Force Wireless and "restart adb": `adb tcpip <port>` is for the USB-attached
    // phone only (-d). Without it adb picks whatever single device is attached, which may be a
    // paired phone it auto-connected over Wi-Fi, whose wireless-debugging link the restart drops.
    void startup_tcpip_targets_the_usb_device_only()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString config = dir.filePath(QStringLiteral("config"));
        {
            sp::DeviceStore store(QDir(config).filePath(QStringLiteral("devices.json")));
            store.remember(kPixelEndpoint, kPixelSerial);
            QVERIFY(store.save());
        }
        const QString adbLog = dir.filePath(QStringLiteral("adb.log"));
        qputenv("FAKE_ADB_LOG", adbLog.toLocal8Bit());
        auto unset = qScopeGuard([] { qunsetenv("FAKE_ADB_LOG"); });
        Rig rig(config);
        QVERIFY(rig.controller->settings()->restartAdbOnLaunch);   // the defaults
        QVERIFY(rig.controller->settings()->forceWirelessAdb);
        QVERIFY(rig.startAndDetect());

        QFile f(adbLog);
        QVERIFY(f.open(QIODevice::ReadOnly | QIODevice::Text));
        const QStringList lines = QString::fromUtf8(f.readAll()).split(QLatin1Char('\n'));
        const QStringList tcpip = lines.filter(QStringLiteral("tcpip"));
        QCOMPARE(tcpip, QStringList{QStringLiteral("-d tcpip 5555")});
    }

    // The device menu's "Switch USB → Wi-Fi" and a Force Wireless connect both run `adb tcpip` +
    // `adb connect`: never both at once for one device (the second restart of adbd breaks the
    // first one's connect).
    void wifi_switch_runs_once_per_device()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString adbLog = dir.filePath(QStringLiteral("adb.log"));
        qputenv("FAKE_ADB_LOG", adbLog.toLocal8Bit());
        qputenv("FAKE_ADB_SCENARIO", "usb");
        auto unset = qScopeGuard([] {
            qunsetenv("FAKE_ADB_LOG");
            qunsetenv("FAKE_ADB_SCENARIO");
        });
        Rig rig(dir.filePath(QStringLiteral("config")));
        AppController& c = *rig.controller;
        c.settings()->restartAdbOnLaunch = false;
        QVERIFY(c.window()->sidebar()->forceWireless());   // the default
        QVERIFY(rig.startAndDetect());
        QVERIFY(QFile::remove(adbLog));

        emit c.window()->sidebar()->deviceAction(kPixelSerial, QStringLiteral("tcpip"));
        c.connectTo(kPixelSerial, false);   // Force Wireless would switch it a second time
        QVERIFY2(consoleText(c).contains(QStringLiteral("%1 is switching to Wi-Fi").arg(kPixelSerial)), qPrintable(consoleText(c)));
        QTRY_VERIFY2_WITH_TIMEOUT(consoleText(c).contains(QStringLiteral("%1 is now reachable as %2.").arg(kPixelSerial, kPixelEndpoint)),
                                  qPrintable(consoleText(c)), 15000);
        QCOMPARE(c.sessionCount(), 0);
        QFile f(adbLog);
        QVERIFY(f.open(QIODevice::ReadOnly | QIODevice::Text));
        const QString lines = QString::fromUtf8(f.readAll());
        QCOMPARE(lines.count(QStringLiteral("tcpip 5555")), 1);

        // The other way round: a Force Wireless connect is switching, the menu waits for it.
        c.connectTo(kPixelSerial, false);
        emit c.window()->sidebar()->deviceAction(kPixelSerial, QStringLiteral("tcpip"));
        QVERIFY2(consoleText(c).contains(QStringLiteral("Force Wireless: %1 is already switching to Wi-Fi.").arg(kPixelSerial)),
                 qPrintable(consoleText(c)));
        QCOMPARE(consoleText(c).count(QStringLiteral("Switching %1 to Wi-Fi").arg(kPixelSerial)), 1);
    }

    // A paired phone that adb connected by itself over mDNS ("adb-<serial>-<id>._adb-tls-connect._tcp")
    // is on Wi-Fi already: neither the menu's switch nor Force Wireless may run `adb tcpip` on it
    // (that restarts adbd in plain TCP mode and drops the wireless-debugging connection).
    void mdns_device_is_never_switched_to_wifi()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString adbLog = dir.filePath(QStringLiteral("adb.log"));
        const QString mdns = QStringLiteral("adb-2B141FDH2004G3-AbCdEf._adb-tls-connect._tcp");
        qputenv("FAKE_ADB_LOG", adbLog.toLocal8Bit());
        qputenv("FAKE_ADB_DEVICES", "mdns");
        auto unset = qScopeGuard([] {
            qunsetenv("FAKE_ADB_LOG");
            qunsetenv("FAKE_ADB_DEVICES");
        });
        Rig rig(dir.filePath(QStringLiteral("config")));
        AppController& c = *rig.controller;
        c.settings()->restartAdbOnLaunch = false;
        QVERIFY(c.window()->sidebar()->forceWireless());   // the default
        QVERIFY(rig.startAndDetect());
        QVERIFY2(consoleText(c).contains(QStringLiteral("Found: ") + mdns), qPrintable(consoleText(c)));

        emit c.window()->sidebar()->deviceAction(mdns, QStringLiteral("tcpip"));
        QVERIFY2(consoleText(c).contains(QStringLiteral("%1 is already connected over Wi-Fi.").arg(mdns)),
                 qPrintable(consoleText(c)));
        c.connectTo(mdns, false);   // no server jar here: the tab does not open, which is fine
        QTest::qWait(500);
        QVERIFY2(!consoleText(c).contains(QStringLiteral("Switching")), qPrintable(consoleText(c)));
        QFile f(adbLog);
        QVERIFY(f.open(QIODevice::ReadOnly | QIODevice::Text));
        const QString lines = QString::fromUtf8(f.readAll());
        QVERIFY2(!lines.contains(QStringLiteral("tcpip")), qPrintable(lines));
        QVERIFY2(!lines.contains(QStringLiteral("wlan0")), qPrintable(lines));
    }

    // One device online over USB and Wi-Fi that nobody remembers yet (e.g. right after the device
    // menu's "Switch USB → Wi-Fi") is one row, like a remembered one, keyed by its Wi-Fi serial.
    void unremembered_device_on_two_transports_is_one_row()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        sp::DeviceStore store(dir.filePath(QStringLiteral("devices.json")));
        sp::ui::DeviceDirectory directory(&store);
        const auto online = [](const QString& serial, const QString& hw, const QString& model) {
            sp::DiscoveredDevice d;
            d.entry.serial = serial;
            d.entry.state = QStringLiteral("device");
            d.hwSerial = hw;
            d.model = model;
            return d;
        };
        directory.setOnline({online(kPixelSerial, kPixelSerial, QStringLiteral("Pixel 8 Pro")),
                             online(QStringLiteral("37011FDJH000A7"), QStringLiteral("37011FDJH000A7"), QStringLiteral("Pixel 7")),
                             online(kPixelEndpoint, kPixelSerial, QStringLiteral("Pixel 8 Pro"))},
                            {});
        QStringList looked;
        const QList<sp::ui::SidebarDevice> rows = directory.rows([&looked](const QString& serial, bool* connected, QColor*) {
            looked << serial;
            if (serial != kPixelSerial)
                return false;
            *connected = true;   // a session runs over USB
            return true;
        });
        QCOMPARE(rows.size(), 2);
        QCOMPARE(rows.at(0).id, kPixelEndpoint);
        QCOMPARE(rows.at(0).serialOrEndpoint, kPixelEndpoint);
        QCOMPARE(rows.at(0).title, QStringLiteral("Pixel 8 Pro"));
        QVERIFY(rows.at(0).subtitle.startsWith(kPixelEndpoint));
        QVERIFY2(rows.at(0).connected, qPrintable(looked.join(QLatin1Char(' '))));   // its USB session counts
        QCOMPARE(rows.at(1).id, QStringLiteral("37011FDJH000A7"));
        QVERIFY(!rows.at(1).connected);
    }

    // A remembered phone adb lists twice over Wi-Fi: as the ip:port Detect connects and as the mDNS
    // serial adb connected by itself. Its tab runs on the mDNS serial (adb's order changed since
    // the connect): the row still shows LIVE, and with it the menu's Disconnect.
    void remembered_device_is_live_under_any_of_its_online_serials()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString mdns = QStringLiteral("adb-2B141FDH2004G3-AbCdEf._adb-tls-connect._tcp");
        sp::DeviceStore store(dir.filePath(QStringLiteral("devices.json")));
        store.remember(kPixelEndpoint, kPixelSerial, QStringLiteral("Pixel 8 Pro"));
        sp::ui::DeviceDirectory directory(&store);
        const auto online = [](const QString& serial) {
            sp::DiscoveredDevice d;
            d.entry.serial = serial;
            d.entry.state = QStringLiteral("device");
            d.hwSerial = kPixelSerial;
            d.model = QStringLiteral("Pixel 8 Pro");
            return d;
        };
        directory.setOnline({online(kPixelEndpoint), online(mdns)}, {});
        QStringList looked;
        const QList<sp::ui::SidebarDevice> rows = directory.rows([&](const QString& serial, bool* connected, QColor*) {
            looked << serial;
            if (serial != mdns)
                return false;
            *connected = true;
            return true;
        });
        QCOMPARE(rows.size(), 1);
        QCOMPARE(rows.at(0).id, kPixelSerial);
        QVERIFY2(rows.at(0).connected, qPrintable(looked.join(QLatin1Char(' '))));
    }

    // An "ep:" id the UI still holds (an open menu or dialog, the saved dual pane pair) after Detect
    // merged that record into its hardware serial's: the device's, never an adb serial "ep:...".
    void merged_endpoint_id_still_finds_the_device()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        sp::DeviceStore store(dir.filePath(QStringLiteral("devices.json")));
        const QString stale = store.remember(kPixelEndpoint).id;
        QCOMPARE(stale, QStringLiteral("ep:") + kPixelEndpoint);
        sp::ui::DeviceDirectory directory(&store);
        QCOMPARE(directory.serialFor(stale), kPixelEndpoint);
        QVERIFY(directory.remembered(stale));

        store.remember(kPixelEndpoint, kPixelSerial, QStringLiteral("Pixel 8 Pro"));
        QVERIFY(!store.byId(stale));
        QCOMPARE(directory.serialFor(stale), kPixelEndpoint);
        QVERIFY(directory.sessionKeys(stale).contains(kPixelEndpoint));
        QVERIFY(directory.remembered(stale));
        QCOMPARE(directory.remembered(stale)->id, kPixelSerial);
        QCOMPARE(directory.recordFor(stale, kPixelEndpoint)->id, kPixelSerial);
    }

    // A phone remembered over USB, now online only as the mDNS serial adb connected by itself
    // (`adb mdns services` did not resolve it, so it has no endpoint yet): it is on Wi-Fi, not USB.
    void remembered_device_on_mdns_only_is_not_labelled_usb()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString mdns = QStringLiteral("adb-2B141FDH2004G3-AbCdEf._adb-tls-connect._tcp");
        sp::DeviceStore store(dir.filePath(QStringLiteral("devices.json")));
        store.remember(QString(), kPixelSerial, QStringLiteral("Pixel 8 Pro"));
        QVERIFY(store.byId(kPixelSerial)->endpoints.isEmpty());
        sp::ui::DeviceDirectory directory(&store);
        sp::DiscoveredDevice d;
        d.entry.serial = mdns;
        d.entry.state = QStringLiteral("device");
        d.hwSerial = kPixelSerial;
        d.model = QStringLiteral("Pixel 8 Pro");
        directory.setOnline({d}, {});
        const QList<sp::ui::SidebarDevice> rows = directory.rows([](const QString&, bool*, QColor*) { return false; });
        QCOMPARE(rows.size(), 1);
        QCOMPARE(rows.at(0).serialOrEndpoint, mdns);
        QVERIFY2(rows.at(0).subtitle.startsWith(mdns), qPrintable(rows.at(0).subtitle));
    }

    void forget_device_saves_store()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        Rig rig(dir.path());
        AppController& c = *rig.controller;
        c.settings()->restartAdbOnLaunch = false;
        c.store()->remember(kPixelEndpoint);   // known before startup: Detect refreshes it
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

        // The next Detect lists it again but does not re-remember it.
        QSignalSpy detected(&c, &AppController::detectFinished);
        c.detect();
        QVERIFY(detected.wait(10000));
        QVERIFY(c.store()->devices().isEmpty());
        QCOMPARE(rows(c).size(), 1);
    }

    // An unreadable devices.json / settings.json is moved aside before anything can save over it.
    void unreadable_config_is_backed_up_not_overwritten()
    {
        for (const QString& name : {QStringLiteral("devices.json"), QStringLiteral("settings.json")}) {
            QTemporaryDir dir;
            QVERIFY(dir.isValid());
            const QByteArray garbage("{ not json");
            const QString path = dir.filePath(name);
            {
                QFile f(path);
                QVERIFY(f.open(QIODevice::WriteOnly));
                f.write(garbage);
            }
            Rig rig(dir.path());
            AppController& c = *rig.controller;
            QVERIFY(rig.startAndDetect());

            const QStringList backups = QDir(dir.path()).entryList({name + QStringLiteral(".bad-*")}, QDir::Files);
            QCOMPARE(backups.size(), 1);
            static const QRegularExpression stamp(QStringLiteral(R"(\.bad-\d{8}-\d{6}$)"));
            QVERIFY2(stamp.match(backups.first()).hasMatch(), qPrintable(backups.first()));
            const QString backup = dir.filePath(backups.first());
            QCOMPARE(fileBytes(backup), garbage);
            const QString log = consoleText(c);
            QVERIFY2(log.contains(QStringLiteral("WARNING: ")) && log.contains(QDir::toNativeSeparators(backup)), qPrintable(log));
            QVERIFY(toastShown(QDir::toNativeSeparators(backup)) || toastShown(backups.first()));

            // The next save writes a fresh, valid file next to the backup.
            if (name == QLatin1String("devices.json")) {
                c.store()->remember(kPixelEndpoint);
                QVERIFY(c.store()->save());
                sp::DeviceStore saved(path);
                QVERIFY(saved.load());
                QVERIFY(saved.byEndpoint(kPixelEndpoint).has_value());
            } else {
                QVERIFY(c.settings()->save());
                sp::Settings saved(path);
                QVERIFY(saved.load());
            }
            QCOMPARE(fileBytes(backup), garbage);
        }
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

    void fullscreen_restored_with_geometry_and_f11_leaves_it()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        sp::Settings settings(dir.filePath(QStringLiteral("settings.json")));
        {
            MainWindow w(&settings, nullptr);
            w.show();
            QVERIFY(QTest::qWaitForWindowExposed(&w));
            w.setFullscreenMode(true);
            QVERIFY(w.isFullScreen());
            QVERIFY(w.close());   // stores the geometry (full screen included) in `settings`
        }
        QVERIFY(!settings.windowGeometry.isEmpty());
        MainWindow again(&settings, nullptr);
        QVERIFY(again.isFullscreenMode());   // in sync with the restored state
        again.show();
        QVERIFY(QTest::qWaitForWindowExposed(&again));
        QSignalSpy toggled(&again, &MainWindow::fullscreenToggled);
        again.setFullscreenMode(false);   // what F11 does: not a no-op
        QCOMPARE(toggled.count(), 1);
        QVERIFY(!again.isFullscreenMode());
        QVERIFY(!again.isFullScreen());
    }

    // Found by review: leaving full screen always called showNormal(), so a maximised window came
    // back un-maximised after F11, F11.
    void fullscreen_round_trip_keeps_maximized()
    {
        MainWindow w(nullptr, nullptr);
        w.showMaximized();
        QVERIFY(QTest::qWaitForWindowExposed(&w));
        QVERIFY(w.isMaximized());
        w.setFullscreenMode(true);
        QVERIFY(w.isFullScreen());
        w.setFullscreenMode(false);
        QVERIFY(!w.isFullScreen());
        QVERIFY(w.isMaximized());

        w.showNormal();   // and a normal window stays normal
        w.setFullscreenMode(true);
        w.setFullscreenMode(false);
        QVERIFY(!w.isMaximized());
        QVERIFY(!w.isFullScreen());
    }

    // Found by review: a Detect pass that lands while the Rename dialog is open may fold the
    // endpoint-only record into the device's hardware record; the nickname then went to an id that
    // no longer existed (lost), while the console said "Renamed".
    void rename_lands_on_the_merged_record()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        AppController c(dir.path());
        const QString epId = c.store()->remember(kPixelEndpoint).id;
        QVERIFY(epId.startsWith(QLatin1String("ep:")));
        QTimer::singleShot(0, &c, [&c] {
            c.store()->remember(kPixelEndpoint, kPixelSerial);   // what Discovery does once it knows the hw serial
            auto* dlg = qobject_cast<QInputDialog*>(QApplication::activeModalWidget());
            QVERIFY(dlg);
            dlg->setTextValue(QStringLiteral("Desk phone"));
            dlg->accept();
        });
        c.renameDevice(epId);
        QVERIFY(!c.store()->byId(epId).has_value());
        const std::optional<sp::DeviceRecord> merged = c.store()->byId(kPixelSerial);
        QVERIFY(merged.has_value());
        QCOMPARE(merged->nickname, QStringLiteral("Desk phone"));
        sp::DeviceStore saved(dir.filePath(QStringLiteral("devices.json")));
        QVERIFY(saved.load());
        QCOMPARE(saved.byId(kPixelSerial)->nickname, QStringLiteral("Desk phone"));
    }

    // No header bar over the tabs: Settings opens from the sidebar's button, once (a second click
    // raises the open dialog).
    void settings_opens_from_sidebar()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        AppController c(dir.path());
        MainWindow* w = c.window();
        for (const char* gone : {"header", "titleLabel", "statusLabel", "settingsButton"})
            QVERIFY2(!w->findChild<QWidget*>(QLatin1String(gone)), gone);

        QVERIFY(!w->findChild<sp::ui::SettingsDialog*>());
        w->sidebar()->settingsButton()->click();
        auto* dlg = w->findChild<sp::ui::SettingsDialog*>();
        QVERIFY(dlg);
        QVERIFY(dlg->isVisible());
        w->sidebar()->settingsButton()->click();
        QCOMPARE(w->findChildren<sp::ui::SettingsDialog*>().size(), 1);
        dlg->reject();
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

    void tabs_are_movable_except_console()
    {
        MainWindow w(nullptr, nullptr);
        QTabWidget* tabs = w.tabs();
        QTabBar* bar = tabs->tabBar();
        QWidget* console = w.console();
        auto* a = new QWidget;
        auto* b = new QWidget;
        auto* d = new QWidget;
        w.addSessionTab(a, QStringLiteral("A"), QColor(Qt::red));
        w.addSessionTab(b, QStringLiteral("B"), QColor(Qt::green));
        w.addSessionTab(d, QStringLiteral("D"), QColor(Qt::blue));
        w.resize(900, 600);
        w.show();
        QVERIFY(QTest::qWaitForWindowExposed(&w));
        QVERIFY(bar->isMovable());

        bar->moveTab(2, 1);   // session tabs swap
        QCOMPARE(tabs->widget(0), console);
        QCOMPARE(tabs->widget(1), b);
        QCOMPARE(tabs->widget(2), a);
        QCOMPARE(tabs->widget(3), d);
        bar->moveTab(1, 0);   // would push the Console to 1: undone
        QCOMPARE(tabs->widget(0), console);
        QCOMPARE(tabs->tabText(0), QStringLiteral("Console"));
        QCOMPARE(tabs->widget(1), b);
        bar->moveTab(0, 3);   // the Console itself: stays
        QCOMPARE(tabs->widget(0), console);
        QCOMPARE(tabs->widget(1), b);
        QCOMPARE(tabs->widget(2), a);
        QCOMPARE(tabs->widget(3), d);
        QCOMPARE(bar->tabButton(0, QTabBar::RightSide), nullptr);   // still not closable

        // A real drag of the last tab all the way left stops right after the Console.
        dragTab(bar, 3, 2);
        QCOMPARE(tabs->widget(0), console);
        QCOMPARE(tabs->widget(1), d);
        QCOMPARE(tabs->widget(2), b);
        QCOMPARE(tabs->widget(3), a);
        // Dragging the Console to the right moves nothing (and selects it).
        dragTab(bar, 0, bar->width() - 2);
        QCOMPARE(tabs->widget(0), console);
        QCOMPARE(tabs->widget(1), d);
        QCOMPARE(tabs->currentIndex(), 0);
        // A drag between session tabs still works.
        dragTab(bar, 1, bar->tabRect(3).right() - 2);
        QCOMPARE(tabs->widget(0), console);
        QCOMPARE(tabs->widget(3), d);
    }

    void middle_click_closes_session_tab()
    {
        MainWindow w(nullptr, nullptr);
        QTabBar* bar = w.tabs()->tabBar();
        w.addSessionTab(new QWidget, QStringLiteral("A"), QColor(Qt::red));
        w.addSessionTab(new QWidget, QStringLiteral("B"), QColor(Qt::green));
        w.resize(900, 600);
        w.show();
        QVERIFY(QTest::qWaitForWindowExposed(&w));
        QSignalSpy closeSpy(&w, &MainWindow::tabCloseRequested);

        QTest::mouseClick(bar, Qt::MiddleButton, {}, bar->tabRect(2).center());
        QCOMPARE(closeSpy.count(), 1);
        QCOMPARE(closeSpy.at(0).at(0).toInt(), 2);
        QCOMPARE(w.tabs()->count(), 3);   // the receiver stops the session; the window removes nothing
        QTest::mouseClick(bar, Qt::MiddleButton, {}, bar->tabRect(0).center());   // the Console
        QCOMPARE(closeSpy.count(), 1);
        QTest::mousePress(bar, Qt::MiddleButton, {}, bar->tabRect(1).center());   // pressed on one, released on another
        QTest::mouseRelease(bar, Qt::MiddleButton, {}, bar->tabRect(2).center());
        QCOMPARE(closeSpy.count(), 1);
        QTest::mouseClick(bar, Qt::LeftButton, {}, bar->tabRect(1).center());   // left: just selects
        QCOMPARE(closeSpy.count(), 1);
        QCOMPARE(w.tabs()->currentIndex(), 1);
        QTest::mouseClick(bar, Qt::MiddleButton, {}, bar->tabRect(1).center());
        QCOMPARE(closeSpy.count(), 2);
        QCOMPARE(closeSpy.at(1).at(0).toInt(), 1);
    }

    void double_click_session_tab_requests_detach()
    {
        MainWindow w(nullptr, nullptr);
        QTabBar* bar = w.tabs()->tabBar();
        w.addSessionTab(new QWidget, QStringLiteral("A"), QColor(Qt::red));
        w.resize(900, 600);
        w.show();
        QVERIFY(QTest::qWaitForWindowExposed(&w));
        QSignalSpy detachSpy(&w, &MainWindow::detachRequested);

        QTest::mouseDClick(bar, Qt::LeftButton, {}, bar->tabRect(0).center());   // the Console: not detachable
        QTest::qWait(50);
        QCOMPARE(detachSpy.count(), 0);
        QCOMPARE(w.tabs()->currentIndex(), 0);
        // Queued: the receiver takes the page out of the tab bar outside the bar's own mouse handler.
        QTest::mouseDClick(bar, Qt::LeftButton, {}, bar->tabRect(1).center());
        QTRY_COMPARE(detachSpy.count(), 1);
        QCOMPARE(detachSpy.at(0).at(0).toInt(), 1);
        QCOMPARE(w.tabs()->count(), 2);   // the receiver moves the page
    }

    void insert_session_tab_after_console()
    {
        MainWindow w(nullptr, nullptr);
        auto* a = new QWidget;
        auto* b = new QWidget;
        w.addSessionTab(a, QStringLiteral("A"), QColor(Qt::red));
        w.tabs()->setCurrentIndex(0);
        QCOMPARE(w.insertSessionTab(1, b, QStringLiteral("B"), QColor(Qt::green)), 1);
        QCOMPARE(w.tabs()->widget(1), b);
        QCOMPARE(w.tabs()->widget(2), a);
        QCOMPARE(w.tabs()->tabText(1), QStringLiteral("B"));
        QCOMPARE(w.tabs()->currentIndex(), 1);
        QVERIFY(w.tabs()->tabBar()->tabButton(1, QTabBar::RightSide) != nullptr);   // closable
        auto* c = new QWidget;
        QCOMPARE(w.insertSessionTab(0, c, QStringLiteral("C"), QColor(Qt::blue)), 1);   // never before the Console
        QCOMPARE(w.tabs()->widget(0), static_cast<QWidget*>(w.console()));
        QCOMPARE(w.tabs()->widget(1), c);
        // A nickname's "&" is shown, not turned into a mnemonic.
        w.insertSessionTab(1, new QWidget, QStringLiteral("R&D"), QColor(Qt::blue));
        QCOMPARE(w.tabs()->tabText(1), QStringLiteral("R&&D"));
        w.addSessionTab(new QWidget, QStringLiteral("Q&A"), QColor(Qt::blue));
        QCOMPARE(w.tabs()->tabText(w.tabs()->count() - 1), QStringLiteral("Q&&A"));
    }

    // Found by the live GUI run on Windows (gui_live_test): the theme had no QTabBar rule, so the
    // native style drew light tabs under the theme's pale text and the tab titles were unreadable.
    // The tab bar now follows the dark theme on every platform: dark fills, bright titles.
    void session_tabs_use_the_dark_theme()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        AppController c(dir.path());
        MainWindow* w = c.window();
        w->addSessionTab(new QWidget, QStringLiteral("Pixel 8 Pro"), QColor(Qt::red));
        w->resize(900, 600);
        w->show();
        QVERIFY(QTest::qWaitForWindowExposed(w));
        QTabBar* bar = w->tabs()->tabBar();
        const QImage img = bar->grab().toImage();
        const auto fillAndPeak = [&](int index, QColor* fill, int* peak) {
            const QRect r = bar->tabRect(index);
            *fill = img.pixelColor(r.center().x(), r.top() + 3);
            *peak = 0;
            for (int y = r.top() + 1; y < r.bottom(); ++y)
                for (int x = r.left() + 1; x < r.right(); ++x)
                    *peak = std::max(*peak, qGray(img.pixel(x, y)));
        };
        QColor fill;
        int peak = 0;
        fillAndPeak(1, &fill, &peak);   // selected
        QCOMPARE(fill.name(), QLatin1String(sp::ui::theme::kBgInput));
        QVERIFY2(peak > 180, qPrintable(QString::number(peak)));   // the title is bright on it
        fillAndPeak(0, &fill, &peak);   // Console, not selected
        QCOMPARE(fill.name(), QLatin1String(sp::ui::theme::kBgPanel));
        QVERIFY2(peak > 100, qPrintable(QString::number(peak)));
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
        QCOMPARE(w->findChild<QLabel*>(QStringLiteral("statusBarLabel"))->text(), QStringLiteral("connected → 10.0.0.7"));
        QVERIFY(w->findChild<QLabel*>(QStringLiteral("statusDot"))->styleSheet().contains(
            QLatin1String(sp::ui::theme::kAccent)));
    }
};

QTEST_MAIN(MainWindowTest)
#include "main_window_test.moc"
