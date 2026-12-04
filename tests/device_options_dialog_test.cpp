#include "sp/DeviceRecord.h"
#include "sp/DeviceStore.h"
#include "sp/SessionOptions.h"
#include "sp/Settings.h"
#include "sp/adb/AdbClient.h"
#include "sp/session/ScrcpySession.h"
#include "sp/ui/AppController.h"
#include "sp/ui/ConsoleWidget.h"
#include "sp/ui/DeviceOptionsDialog.h"
#include "sp/ui/DeviceRow.h"
#include "sp/ui/Fonts.h"
#include "sp/ui/MainWindow.h"
#include "sp/ui/OptionsPanel.h"
#include "sp/ui/SessionTab.h"
#include "sp/ui/Sidebar.h"
#include "sp/ui/Theme.h"

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDateTime>
#include <QDeadlineTimer>
#include <QHostAddress>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QPointer>
#include <QProcess>
#include <QPushButton>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QSlider>
#include <QTabWidget>
#include <QTcpServer>
#include <QTemporaryDir>
#include <QtTest>

#include <algorithm>
#include <memory>

using sp::DeviceRecord;
using sp::ScrcpySession;
using sp::SessionOptions;
using sp::ui::AppController;
using sp::ui::DeviceOptionsDialog;
using sp::ui::Fonts;
using sp::ui::OptionsPanel;
using sp::ui::SessionTab;
using sp::ui::Sidebar;
using State = ScrcpySession::State;

namespace {

const QString kFakeAdb = QStringLiteral(TESTS_DIR "/fake_adb.py");
const QString kPixelSerial = QStringLiteral("2B141FDH2004G3");
const QString kPixelEndpoint = QStringLiteral("192.168.1.190:5555");
const QString kOfflineEndpoint = QStringLiteral("10.0.0.7:5555");
const QString kSecondSerial = QStringLiteral("37011FDJH000A7");      // FAKE_ADB_DEVICES=two
const QString kSecondEndpoint = QStringLiteral("192.168.1.191:5555");
const QString kJar = QStringLiteral("C:/fake/scrcpy-server-v3.3.4");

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

template <typename T>
T* child(const QObject* parent, const char* name)
{
    T* w = parent->findChild<T*>(QLatin1String(name));
    if (!w)
        qWarning("missing child %s", name);
    return w;
}

QByteArray json(const SessionOptions& o)
{
    return QJsonDocument(o.toJson()).toJson(QJsonDocument::Compact);
}

SessionOptions nonDefaultOptions()
{
    SessionOptions o;
    o.codec = SessionOptions::Codec::H265;
    o.bitrateMbps = 15;
    o.maxSize = 720;
    o.maxFps = 60;
    o.stayAwake = false;
    o.showTouches = false;
    o.turnScreenOff = false;
    o.viewOnly = true;
    o.keyboard = SessionOptions::Keyboard::Uhid;
    o.orientation = 90;
    o.crop = QStringLiteral("1080:1920:0:0");
    o.fullscreen = true;
    o.alwaysOnTop = true;
    o.borderless = true;
    o.autoReconnect = false;
    o.powerOffOnClose = true;
    o.clipboardAutosync = false;
    o.recordEnabled = true;
    o.recordPath = QStringLiteral("C:/rec/session.mp4");
    return o;
}

DeviceRecord pixelRecord()
{
    DeviceRecord r;
    r.id = kPixelSerial;
    r.model = QStringLiteral("Pixel 8 Pro");
    r.endpoints = QStringList{kPixelEndpoint};
    return r;
}

quint16 freePort()
{
    QTcpServer probe;
    if (!probe.listen(QHostAddress::LocalHost, 0))
        return 0;
    return probe.serverPort();
}

bool adbBusy(sp::AdbClient* adb)
{
    const QList<QProcess*> procs = adb->findChildren<QProcess*>();
    return std::any_of(procs.begin(), procs.end(), [](QProcess* p) { return p->state() != QProcess::NotRunning; });
}

// Fire-and-forget adb calls (e.g. "forward --remove") may still run after a session stopped.
void settleAdb(sp::AdbClient* adb)
{
    QDeadlineTimer deadline(5000);
    while (adbBusy(adb) && !deadline.hasExpired())
        QTest::qWait(20);
    for (QProcess* p : adb->findChildren<QProcess*>()) {
        if (p->state() != QProcess::NotRunning) {
            p->kill();
            p->waitForFinished(3000);
        }
    }
}

// A controller on a temp config dir that talks to fake_adb.py and opens native tabs on the fake
// server's port.
struct AppRig {
    AppRig(const QString& dir, quint16 port)
        : controller(std::make_unique<AppController>(dir))
    {
        controller->setAdbClient(&adb);
        controller->settings()->restartAdbOnLaunch = false;
        controller->setServerJarPathForTests(kJar);
        controller->setNativePortRangeForTests(port, port);
    }

    ~AppRig()
    {
        controller.reset();   // stops (joins) every native session
        settleAdb(&adb);
    }

    bool startAndDetect()
    {
        QSignalSpy detected(controller.get(), &AppController::detectFinished);
        controller->startup();
        return detected.wait(10000);
    }

    QString console() const { return controller->window()->console()->plainText(); }
    QTabWidget* tabs() const { return controller->window()->tabs(); }
    SessionTab* sessionTab(int index) const { return qobject_cast<SessionTab*>(tabs()->widget(index)); }
    DeviceOptionsDialog* dialog() const { return controller->window()->findChild<DeviceOptionsDialog*>(); }

    const sp::ui::SidebarDevice* row(const QString& id) const
    {
        for (sp::ui::DeviceRow* r : controller->window()->sidebar()->findChildren<sp::ui::DeviceRow*>())
            if (r->device().id == id)
                return &r->device();
        return nullptr;
    }

    sp::AdbClient adb{QStringLiteral(TESTS_PYTHON), {kFakeAdb}};
    std::unique_ptr<AppController> controller;
};

} // namespace

class DeviceOptionsDialogTest : public QObject {
    Q_OBJECT

    quint16 m_port = 0;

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
        qputenv("FAKE_ADB_SCENARIO", "noreverse");   // forward mode: the fake server listens
        m_port = freePort();
        QVERIFY(m_port != 0);
        qputenv("FAKE_SCRCPY_PORT", QByteArray::number(m_port));
        qunsetenv("FAKE_SCRCPY_FLAGS");
    }

    void cleanup()
    {
        qunsetenv("FAKE_ADB_SCENARIO");
        qunsetenv("FAKE_SCRCPY_PORT");
        qunsetenv("FAKE_SCRCPY_FLAGS");
    }

    // The option widgets live in OptionsPanel now; the sidebar embeds one and forwards to it
    // (sidebar_test's options_roundtrip covers the sidebar side unchanged).
    void options_panel_roundtrip_unchanged()
    {
        Fonts fonts;
        OptionsPanel panel(&fonts);
        QList<SessionOptions> emitted;
        connect(&panel, &OptionsPanel::optionsChanged, this, [&](const SessionOptions& o) { emitted.append(o); });

        QVERIFY(panel.options() == SessionOptions{});
        QStringList labels;
        for (const QLabel* l : panel.findChildren<QLabel*>())
            labels << l->text();
        for (const char* section : {"SCRCPY OPTIONS", "WINDOW & INPUT", "CAPTURE & RELIABILITY"})
            QVERIFY2(labels.contains(QLatin1String(section)), section);
        // The sidebar-only controls stay in the sidebar.
        QVERIFY(!panel.findChild<QCheckBox*>(QStringLiteral("forceWireless")));
        QVERIFY(!panel.findChild<QCheckBox*>(QStringLiteral("externalMode")));

        const SessionOptions o = nonDefaultOptions();
        panel.setOptions(o);
        QCOMPARE(emitted.size(), 0);
        QCOMPARE(json(panel.options()), json(o));
        QCOMPARE(child<QLabel>(&panel, "bitrateValue")->text(), QStringLiteral("15 Mbps"));
        child<QCheckBox>(&panel, "stayAwake")->click();
        QCOMPARE(emitted.size(), 1);
        QVERIFY(emitted.last().stayAwake);
        QCOMPARE(emitted.last().recordPath, o.recordPath);   // no control: kept from setOptions()

        // Through the sidebar: the same widgets, the same values, the signal forwarded.
        Sidebar s(&fonts);
        auto* embedded = s.findChild<OptionsPanel*>();
        QVERIFY(embedded);
        QList<SessionOptions> fromSidebar;
        connect(&s, &Sidebar::optionsChanged, this, [&](const SessionOptions& so) { fromSidebar.append(so); });
        s.setOptions(o);
        QCOMPARE(json(embedded->options()), json(o));
        QCOMPARE(json(s.options()), json(o));
        QCOMPARE(fromSidebar.size(), 0);
        child<QSlider>(embedded, "bitrateSlider")->setValue(4);
        QCOMPARE(fromSidebar.size(), 1);
        QCOMPARE(fromSidebar.last().bitrateMbps, 4);
        QCOMPARE(s.options().bitrateMbps, 4);
        // Force Wireless still sits in SCRCPY OPTIONS, inside the panel's column.
        auto* forceWireless = s.findChild<QCheckBox*>(QStringLiteral("forceWireless"));
        QVERIFY(forceWireless);
        QVERIFY(embedded->isAncestorOf(forceWireless));
    }

    void dialog_fields_reflect_the_record()
    {
        DeviceRecord r = pixelRecord();
        r.nickname = QStringLiteral("Desk");
        r.autoConnect = false;
        r.autoMirror = true;
        SessionOptions globals;
        globals.maxSize = 720;
        Fonts fonts;
        DeviceOptionsDialog dlg(r, globals, &fonts);

        QCOMPARE(dlg.windowTitle(), QStringLiteral("Desk — options"));
        QCOMPARE(child<QLineEdit>(&dlg, "nicknameEdit")->text(), QStringLiteral("Desk"));
        QCOMPARE(child<QLineEdit>(&dlg, "nicknameEdit")->placeholderText(), QStringLiteral("Pixel 8 Pro"));
        QCOMPARE(child<QCheckBox>(&dlg, "autoConnect")->text(), QStringLiteral("Auto-connect on startup"));
        QCOMPARE(child<QCheckBox>(&dlg, "autoMirror")->text(), QStringLiteral("Auto-mirror on startup"));
        QCOMPARE(child<QCheckBox>(&dlg, "customOptions")->text(), QStringLiteral("Use custom options for this device"));
        QVERIFY(!child<QCheckBox>(&dlg, "autoConnect")->isChecked());
        QVERIFY(child<QCheckBox>(&dlg, "autoMirror")->isChecked());
        QVERIFY(!child<QCheckBox>(&dlg, "customOptions")->isChecked());   // no override yet
        auto* panel = child<OptionsPanel>(&dlg, "optionsPanel");
        QVERIFY(!panel->isEnabled());
        QCOMPARE(json(panel->options()), json(globals));   // shows what the device gets today

        // An override is shown over the globals, with custom ticked.
        r.optionsOverride = QJsonObject{{QStringLiteral("bitrateMbps"), 12}};
        DeviceOptionsDialog withOverride(r, globals, &fonts);
        QVERIFY(child<QCheckBox>(&withOverride, "customOptions")->isChecked());
        auto* panel2 = child<OptionsPanel>(&withOverride, "optionsPanel");
        QVERIFY(panel2->isEnabled());
        QCOMPARE(panel2->options().bitrateMbps, 12);
        QCOMPARE(panel2->options().maxSize, 720);

        // Without a nickname the title falls back to the display name.
        r.nickname.clear();
        DeviceOptionsDialog unnamed(r, globals, &fonts);
        QCOMPARE(unnamed.windowTitle(), QStringLiteral("Pixel 8 Pro — options"));
    }

    void dialog_result_custom_options()
    {
        const DeviceRecord r = pixelRecord();
        SessionOptions globals;
        globals.maxSize = 1440;
        DeviceOptionsDialog dlg(r, globals, nullptr);
        child<QCheckBox>(&dlg, "customOptions")->click();
        auto* panel = child<OptionsPanel>(&dlg, "optionsPanel");
        QVERIFY(panel->isEnabled());
        child<QSlider>(panel, "bitrateSlider")->setValue(5);

        const DeviceRecord out = dlg.result();
        QCOMPARE(out.optionsOverride.value(QStringLiteral("bitrateMbps")).toInt(), 5);
        QCOMPARE(out.optionsOverride.value(QStringLiteral("maxSize")).toInt(), 1440);
        SessionOptions expected = globals;
        expected.bitrateMbps = 5;
        QCOMPARE(out.optionsOverride, expected.toJson());   // the full options, not a diff
        QCOMPARE(out.id, r.id);
        QCOMPARE(out.endpoints, r.endpoints);
        QCOMPARE(out.model, r.model);
    }

    void dialog_result_without_custom_is_empty_override()
    {
        DeviceRecord r = pixelRecord();
        DeviceOptionsDialog untouched(r, SessionOptions{}, nullptr);
        QVERIFY(untouched.result().optionsOverride.isEmpty());

        // Unticking custom drops an existing override, even after the panel was edited.
        r.optionsOverride = QJsonObject{{QStringLiteral("bitrateMbps"), 12}};
        DeviceOptionsDialog dlg(r, SessionOptions{}, nullptr);
        child<QSlider>(&dlg, "bitrateSlider")->setValue(3);
        child<QCheckBox>(&dlg, "customOptions")->click();
        QVERIFY(!child<OptionsPanel>(&dlg, "optionsPanel")->isEnabled());
        QVERIFY(dlg.result().optionsOverride.isEmpty());
    }

    void nickname_and_flags_saved()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        AppRig rig(dir.path(), m_port);
        AppController& c = *rig.controller;
        c.store()->upsert(pixelRecord());
        QVERIFY(rig.startAndDetect());
        QVERIFY(!rig.console().contains(QStringLiteral("Auto-mirroring")));

        // Cancel changes nothing.
        emit c.window()->sidebar()->deviceAction(kPixelSerial, QStringLiteral("options"));
        QPointer<DeviceOptionsDialog> dlg = rig.dialog();
        QVERIFY(dlg);
        QVERIFY(dlg->isVisible());
        child<QLineEdit>(dlg, "nicknameEdit")->setText(QStringLiteral("Never saved"));
        child<QPushButton>(dlg, "cancelButton")->click();
        QTRY_VERIFY(dlg.isNull());
        QCOMPARE(c.store()->byId(kPixelSerial)->nickname, QString());

        emit c.window()->sidebar()->deviceAction(kPixelSerial, QStringLiteral("options"));
        dlg = rig.dialog();
        QVERIFY(dlg);
        QCOMPARE(dlg->windowTitle(), QStringLiteral("Pixel 8 Pro — options"));
        child<QLineEdit>(dlg, "nicknameEdit")->setText(QStringLiteral("  Desk phone "));
        child<QCheckBox>(dlg, "autoConnect")->click();   // on by default -> off
        child<QCheckBox>(dlg, "autoMirror")->click();
        child<QCheckBox>(dlg, "customOptions")->click();
        child<QSlider>(dlg, "bitrateSlider")->setValue(6);
        child<QPushButton>(dlg, "primary")->click();
        QTRY_VERIFY(dlg.isNull());

        const std::optional<DeviceRecord> r = c.store()->byId(kPixelSerial);
        QVERIFY(r);
        QCOMPARE(r->nickname, QStringLiteral("Desk phone"));
        QVERIFY(!r->autoConnect);
        QVERIFY(r->autoMirror);
        QCOMPARE(r->optionsOverride.value(QStringLiteral("bitrateMbps")).toInt(), 6);
        QCOMPARE(r->endpoints, QStringList{kPixelEndpoint});   // Detect's data kept
        sp::DeviceStore saved(dir.filePath(QStringLiteral("devices.json")));
        QVERIFY(saved.load());
        QCOMPARE(saved.byId(kPixelSerial)->nickname, QStringLiteral("Desk phone"));
        QVERIFY(saved.byId(kPixelSerial)->autoMirror);
        QTRY_VERIFY(rig.row(kPixelSerial) && rig.row(kPixelSerial)->title == QStringLiteral("Desk phone"));
        QCOMPARE(rig.tabs()->count(), 1);   // auto-mirror is for the next startup, not now

        // A device nobody remembers has no options to edit.
        emit c.window()->sidebar()->deviceAction(QStringLiteral("R5CT1234USB"), QStringLiteral("options"));
        QVERIFY(!rig.dialog());
        QVERIFY2(rig.console().contains(QStringLiteral("R5CT1234USB is not remembered")), qPrintable(rig.console()));
    }

    void last_seen_refreshed_on_connect()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        AppRig rig(dir.path(), m_port);
        AppController& c = *rig.controller;
        c.store()->upsert(pixelRecord());
        QVERIFY(rig.startAndDetect());
        // Long ago, as if Detect had not seen it for a while; the connect itself is a sighting.
        const QDateTime old = QDateTime::currentDateTimeUtc().addDays(-30);
        DeviceRecord r = *c.store()->byId(kPixelSerial);
        r.lastSeen = old;
        c.store()->upsert(r);

        c.connectTo(kPixelSerial, false);
        SessionTab* tab = rig.sessionTab(1);
        QVERIFY(tab);
        QTRY_VERIFY2_WITH_TIMEOUT(tab->session()->state() == State::Streaming, qPrintable(rig.console()), 8000);
        QTRY_VERIFY(c.store()->byId(kPixelSerial)->lastSeen > old.addDays(29));
        sp::DeviceStore saved(c.store()->filePath());
        QVERIFY(saved.load());
        QVERIFY(saved.byId(kPixelSerial)->lastSeen > old.addDays(29));   // and saved
        QCOMPARE(c.store()->devices().size(), 1);   // a refresh, not a new record
    }

    void status_bar_follows_the_current_tab()
    {
        qputenv("FAKE_ADB_SCENARIO", "noreverse,pushfail");   // both tabs end in an error at once
        qputenv("FAKE_ADB_DEVICES", "two");
        auto unset = qScopeGuard([] { qunsetenv("FAKE_ADB_DEVICES"); });
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        AppRig rig(dir.path(), m_port);
        AppController& c = *rig.controller;
        QVERIFY(rig.startAndDetect());
        c.connectTo(kPixelEndpoint, false);
        c.connectTo(kSecondEndpoint, false);
        SessionTab* first = rig.sessionTab(1);
        SessionTab* second = rig.sessionTab(2);
        QVERIFY(first && second);
        QTRY_VERIFY_WITH_TIMEOUT(first->session()->state() == State::Stopped, 5000);
        QTRY_VERIFY_WITH_TIMEOUT(second->session()->state() == State::Stopped, 5000);
        QCOMPARE(rig.tabs()->currentWidget(), second);   // the last one opened is current

        QLabel* bar = c.window()->findChild<QLabel*>(QStringLiteral("statusBarLabel"));
        QLabel* header = c.window()->findChild<QLabel*>(QStringLiteral("statusLabel"));
        QVERIFY(bar && header);
        QCOMPARE(bar->text(), second->statusText());

        // A background tab's status change keeps its dot but not the status bar.
        emit first->statusChanged(QStringLiteral("probe from the background tab"), QColor(Qt::red));
        QCOMPARE(bar->text(), second->statusText());
        QCOMPARE(header->text(), second->statusText());

        // Making a tab current shows its status.
        rig.tabs()->setCurrentWidget(first);
        QCOMPARE(bar->text(), first->statusText());
        QVERIFY(first->statusText().contains(kPixelEndpoint));
        emit second->statusChanged(QStringLiteral("probe from the other tab"), QColor(Qt::red));
        QCOMPARE(bar->text(), first->statusText());
    }

    void auto_mirror_opens_tab_on_startup()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        AppRig rig(dir.path(), m_port);
        AppController& c = *rig.controller;
        DeviceRecord pixel = pixelRecord();
        pixel.autoMirror = true;
        c.store()->upsert(pixel);
        DeviceRecord offline;
        offline.id = QStringLiteral("ep:") + kOfflineEndpoint;
        offline.endpoints = QStringList{kOfflineEndpoint};
        offline.autoMirror = true;   // never answers `devices -l`: no tab
        c.store()->upsert(offline);
        QVERIFY(rig.startAndDetect());

        QCOMPARE(rig.tabs()->count(), 2);
        SessionTab* tab = rig.sessionTab(1);
        QVERIFY(tab);
        QCOMPARE(rig.tabs()->tabText(1), QStringLiteral("Pixel 8 Pro"));
        QTRY_VERIFY2_WITH_TIMEOUT(tab->session()->state() == State::Streaming, qPrintable(rig.console()), 8000);
        QVERIFY(c.hasSession(kPixelEndpoint));
        QCOMPARE(rig.console().count(QStringLiteral("Auto-mirroring")), 1);
        QVERIFY2(rig.console().contains(QStringLiteral("Auto-mirroring Pixel 8 Pro")), qPrintable(rig.console()));
    }

    // Auto-mirror with recording on: no Save dialog at startup, the file gets the suggested name.
    void auto_mirror_records_without_asking()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        AppRig rig(dir.path(), m_port);
        AppController& c = *rig.controller;
        const QString movies = dir.filePath(QStringLiteral("movies"));
        c.settings()->recordDir = movies;
        bool asked = false;
        c.setRecordPathPicker([&](const QString&) {
            asked = true;
            return QString();
        });
        DeviceRecord pixel = pixelRecord();
        pixel.autoMirror = true;
        pixel.optionsOverride = QJsonObject{{QStringLiteral("recordEnabled"), true}};
        c.store()->upsert(pixel);
        QVERIFY(rig.startAndDetect());

        QVERIFY(!asked);
        SessionTab* tab = rig.sessionTab(1);
        QVERIFY2(tab, qPrintable(rig.console()));
        QTRY_VERIFY2_WITH_TIMEOUT(tab->session()->state() == State::Streaming, qPrintable(rig.console()), 8000);
        QVERIFY2(rig.console().contains(QStringLiteral("Auto-mirror: recording ")), qPrintable(rig.console()));
        QTRY_VERIFY2_WITH_TIMEOUT(tab->session()->isRecording(), qPrintable(rig.console()), 4000);
        QTRY_COMPARE_WITH_TIMEOUT(QDir(movies).entryList({QStringLiteral("scrcpy-*.mkv")}, QDir::Files).size(), 1, 4000);
        QVERIFY(!asked);
    }

    void auto_mirror_not_repeated_on_detect()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        AppRig rig(dir.path(), m_port);
        AppController& c = *rig.controller;
        DeviceRecord pixel = pixelRecord();
        pixel.autoMirror = true;
        c.store()->upsert(pixel);
        QVERIFY(rig.startAndDetect());
        QCOMPARE(rig.tabs()->count(), 2);
        QTRY_VERIFY2_WITH_TIMEOUT(rig.sessionTab(1)->session()->state() == State::Streaming, qPrintable(rig.console()), 8000);

        // Already connected: a later Detect neither logs nor opens anything.
        QSignalSpy detected(&c, &AppController::detectFinished);
        c.detect();
        QVERIFY(detected.wait(10000));
        QCOMPARE(rig.tabs()->count(), 2);

        // Closed by the user: a later Detect does not bring it back either.
        c.disconnectSession(kPixelSerial);
        QTRY_VERIFY_WITH_TIMEOUT(rig.tabs()->count() == 1, 4000);
        c.detect();
        QVERIFY(detected.wait(10000));
        QCOMPARE(rig.tabs()->count(), 1);
        QCOMPARE(c.sessionCount(), 0);
        QCOMPARE(rig.console().count(QStringLiteral("Auto-mirroring")), 1);
    }
};

QTEST_MAIN(DeviceOptionsDialogTest)
#include "device_options_dialog_test.moc"
