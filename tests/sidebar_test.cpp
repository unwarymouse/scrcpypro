#include "sp/SessionOptions.h"
#include "sp/Settings.h"
#include "sp/ui/DeviceRow.h"
#include "sp/ui/Fonts.h"
#include "sp/ui/SettingsDialog.h"
#include "sp/ui/Sidebar.h"
#include "sp/ui/Theme.h"

#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QFile>
#include <QFontComboBox>
#include <QFontDatabase>
#include <QFontInfo>
#include <QJsonDocument>
#include <QLabel>
#include <QLayout>
#include <QLineEdit>
#include <QMenu>
#include <QPushButton>
#include <QSignalSpy>
#include <QSlider>
#include <QTemporaryDir>
#include <QtTest>

using sp::SessionOptions;
using sp::Settings;
using sp::ui::DeviceRow;
using sp::ui::Fonts;
using sp::ui::SettingsDialog;
using sp::ui::Sidebar;
using sp::ui::SidebarDevice;

namespace {

// A font family the font combo boxes can select that is not the application default: Arial where
// it is installed (Windows), otherwise the first other installed family.
QString otherFamily()
{
    // Picked once: the tests change the application font, which must not change the answer.
    static const QString picked = [] {
        const QStringList families = QFontDatabase::families();
        if (families.contains(QStringLiteral("Arial")))
            return QStringLiteral("Arial");
        const QString current = QFontInfo(QApplication::font()).family();
        for (const QString& family : families) {
            if (family != current && !QFontDatabase::isPrivateFamily(family))
                return family;
        }
        return current;
    }();
    return picked;
}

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

SidebarDevice dev(const QString& id, const QString& serial, bool online = true)
{
    SidebarDevice d;
    d.id = id;
    d.title = id + QStringLiteral(" title");
    d.subtitle = serial;
    d.serialOrEndpoint = serial;
    d.online = online;
    return d;
}

QList<DeviceRow*> rows(const Sidebar& s)
{
    return s.findChildren<DeviceRow*>();
}

DeviceRow* row(const Sidebar& s, const QString& id)
{
    for (DeviceRow* r : rows(s)) {
        if (r->id() == id)
            return r;
    }
    return nullptr;
}

template <typename T>
T* child(const QObject& parent, const char* name)
{
    T* w = parent.findChild<T*>(QLatin1String(name));
    if (!w)
        qWarning("missing child %s", name);
    return w;
}

QPushButton* connectButton(const Sidebar& s) { return child<QPushButton>(s, "primary"); }
QLineEdit* ipEdit(const Sidebar& s) { return child<QLineEdit>(s, "ipEdit"); }
QLineEdit* portEdit(const Sidebar& s) { return child<QLineEdit>(s, "portEdit"); }

QByteArray json(const SessionOptions& o)
{
    return QJsonDocument(o.toJson()).toJson(QJsonDocument::Compact);
}

void clickRow(DeviceRow* r)
{
    QVERIFY(r);
    QTest::mouseClick(r, Qt::LeftButton, {}, QPoint(5, 5));
}

// Every option differs from the SessionOptions defaults.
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

struct BoolControl {
    const char* name;
    bool SessionOptions::*field;
};

const BoolControl kBoolControls[] = {
    {"stayAwake", &SessionOptions::stayAwake},
    {"showTouches", &SessionOptions::showTouches},
    {"turnScreenOff", &SessionOptions::turnScreenOff},
    {"clipboardAutosync", &SessionOptions::clipboardAutosync},
    {"powerOffOnClose", &SessionOptions::powerOffOnClose},
    {"fullscreen", &SessionOptions::fullscreen},
    {"alwaysOnTop", &SessionOptions::alwaysOnTop},
    {"borderless", &SessionOptions::borderless},
    {"viewOnly", &SessionOptions::viewOnly},
    {"recordEnabled", &SessionOptions::recordEnabled},
    {"autoReconnect", &SessionOptions::autoReconnect},
};

QJsonObject prefsOf(const Settings& s)
{
    QJsonObject o = s.toJson();
    o.remove(QStringLiteral("defaultOptions"));
    o.remove(QStringLiteral("windowGeometry"));
    o.remove(QStringLiteral("splitterState"));
    return o;
}

} // namespace

class SidebarTest : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase()
    {
        g_prevHandler = qInstallMessageHandler(&filteringHandler);
        qApp->setStyleSheet(sp::ui::theme::stylesheet());
    }
    void cleanupTestCase() { qInstallMessageHandler(g_prevHandler); }
    void init() { QTest::failOnWarning(QRegularExpression(QStringLiteral(".*"))); }

    // ── Sidebar ─────────────────────────────────────────────────────────────
    void layout_ports_the_python_sidebar()
    {
        Fonts fonts;
        Sidebar s(&fonts);
        QCOMPARE(s.objectName(), QStringLiteral("panel"));
        QCOMPARE(s.minimumWidth(), 300);
        QCOMPARE(s.maximumWidth(), 300);

        QStringList labels;
        for (const QLabel* l : s.findChildren<QLabel*>())
            labels << l->text();
        for (const char* section : {"DEVICES", "MANUAL CONNECTION", "SCRCPY OPTIONS", "WINDOW & INPUT",
                                    "CAPTURE & RELIABILITY"})
            QVERIFY2(labels.contains(QLatin1String(section)), section);
        QVERIFY(!labels.contains(QStringLiteral("ACTIVE SESSIONS")));   // tabs replace it
        QVERIFY(labels.contains(QStringLiteral("No devices found")));

        QStringList maxSizes;
        auto* maxSize = child<QComboBox>(s, "maxSizeCombo");
        for (int i = 0; i < maxSize->count(); ++i)
            maxSizes << maxSize->itemText(i);
        QCOMPARE(maxSizes, (QStringList{"No limit", "480p", "720p", "1080p", "1440p", "2160p"}));
        QStringList rotations;
        auto* rotate = child<QComboBox>(s, "orientationCombo");
        for (int i = 0; i < rotate->count(); ++i)
            rotations << rotate->itemText(i);
        QCOMPARE(rotations, (QStringList{"Default", "0", "90", "180", "270"}));
        auto* bitrate = child<QSlider>(s, "bitrateSlider");
        QCOMPARE(bitrate->minimum(), 1);
        QCOMPARE(bitrate->maximum(), 20);

        QCOMPARE(child<QCheckBox>(s, "externalMode")->text(), QStringLiteral("Open in external scrcpy window"));
        QVERIFY(!s.externalMode());
        QVERIFY(child<QCheckBox>(s, "recordEnabled")->text().startsWith(QStringLiteral("Record session to file")));
        QVERIFY(json(s.options()) == json(SessionOptions{}));   // a fresh sidebar shows the defaults
        QVERIFY(s.options() == SessionOptions{});
    }

    void connect_disabled_until_selection_or_ip()
    {
        Fonts fonts;
        Sidebar s(&fonts);
        QPushButton* connect = connectButton(s);
        QVERIFY(connect);
        QVERIFY(!connect->isEnabled());
        QVERIFY(!child<QPushButton>(s, "screenshotButton")->isEnabled());

        QTest::keyClicks(ipEdit(s), QStringLiteral("192.168.1.9"));
        QVERIFY(connect->isEnabled());
        ipEdit(s)->clear();
        QVERIFY(!connect->isEnabled());
        QTest::keyClicks(ipEdit(s), QStringLiteral("   "));   // whitespace is not an IP
        QVERIFY(!connect->isEnabled());
        ipEdit(s)->clear();

        s.setDevices({dev("a", "192.168.1.20:5555")});
        QCOMPARE(s.selectedId(), QStringLiteral("a"));
        QVERIFY(connect->isEnabled());
        QVERIFY(child<QPushButton>(s, "screenshotButton")->isEnabled());

        s.setDevices({});
        QCOMPARE(s.selectedId(), QString());
        QCOMPARE(rows(s).size(), 0);
        QVERIFY(child<QLabel>(s, "emptyLabel")->isVisibleTo(&s));
        // The entries still hold the last selection's endpoint, so Connect stays usable.
        QCOMPARE(s.manualEndpoint(), QStringLiteral("192.168.1.20:5555"));
        QVERIFY(connect->isEnabled());
        ipEdit(s)->clear();
        QVERIFY(!connect->isEnabled());
        QVERIFY(!child<QPushButton>(s, "screenshotButton")->isEnabled());
    }

    void manual_endpoint_defaults_port_5555()
    {
        Fonts fonts;
        Sidebar s(&fonts);
        QCOMPARE(s.manualEndpoint(), QString());
        QTest::keyClicks(portEdit(s), QStringLiteral("5556"));
        QCOMPARE(s.manualEndpoint(), QString());   // a port alone is nothing

        QTest::keyClicks(ipEdit(s), QStringLiteral(" 10.0.0.5 "));
        QCOMPARE(s.manualEndpoint(), QStringLiteral("10.0.0.5:5556"));
        portEdit(s)->clear();
        QCOMPARE(s.manualEndpoint(), QStringLiteral("10.0.0.5:5555"));
        QCOMPARE(portEdit(s)->placeholderText(), QStringLiteral("5555"));
        QCOMPARE(ipEdit(s)->placeholderText(), QStringLiteral("192.168.x.x"));

        // A full endpoint typed into the IP entry is taken as is.
        ipEdit(s)->setText(QStringLiteral("10.0.0.7:4444"));
        QCOMPARE(s.manualEndpoint(), QStringLiteral("10.0.0.7:4444"));
    }

    void manual_endpoint_rejects_out_of_range_port()
    {
        Fonts fonts;
        Sidebar s(&fonts);
        QPushButton* button = connectButton(s);
        QTest::keyClicks(ipEdit(s), QStringLiteral("10.0.0.5"));
        for (const char* bad : {"0", "65536", "99999", "00000"}) {
            portEdit(s)->setText(QString::fromLatin1(bad));
            QVERIFY2(s.manualEndpoint().isEmpty(), bad);
            QVERIFY2(!button->isEnabled(), bad);
        }
        for (const char* good : {"1", "65535", "5555"}) {
            portEdit(s)->setText(QString::fromLatin1(good));
            QCOMPARE(s.manualEndpoint(), QStringLiteral("10.0.0.5:") + QString::number(QByteArray(good).toInt()));
            QVERIFY(button->isEnabled());
        }
        // the same check for a whole "ip:port" typed into the IP entry
        portEdit(s)->clear();
        for (const char* bad : {"10.0.0.7:0", "10.0.0.7:70000", "10.0.0.7:", "10.0.0.7:x"}) {
            ipEdit(s)->setText(QString::fromLatin1(bad));
            QVERIFY2(s.manualEndpoint().isEmpty(), bad);
            QVERIFY2(!button->isEnabled(), bad);
        }
        ipEdit(s)->setText(QStringLiteral("10.0.0.7:65535"));
        QCOMPARE(s.manualEndpoint(), QStringLiteral("10.0.0.7:65535"));
        QVERIFY(button->isEnabled());
    }

    void select_row_fills_ip_port()
    {
        Fonts fonts;
        Sidebar s(&fonts);
        s.setDevices({dev("a", "192.168.1.20:5555"), dev("b", "192.168.1.21:40123"), dev("usb", "R5CT1234ABC")});
        QCOMPARE(rows(s).size(), 3);
        QCOMPARE(s.selectedId(), QStringLiteral("a"));   // the first row is selected
        QCOMPARE(ipEdit(s)->text(), QStringLiteral("192.168.1.20"));
        QCOMPARE(portEdit(s)->text(), QStringLiteral("5555"));
        QVERIFY(row(s, "a")->isSelected());
        QCOMPARE(row(s, "a")->objectName(), QStringLiteral("devRow"));
        QCOMPARE(row(s, "a")->styleSheet(), DeviceRow::rowQss(true));

        clickRow(row(s, "b"));
        QCOMPARE(s.selectedId(), QStringLiteral("b"));
        QCOMPARE(ipEdit(s)->text(), QStringLiteral("192.168.1.21"));
        QCOMPARE(portEdit(s)->text(), QStringLiteral("40123"));
        QVERIFY(row(s, "b")->isSelected());
        QVERIFY(!row(s, "a")->isSelected());
        QCOMPARE(row(s, "a")->styleSheet(), DeviceRow::rowQss(false));
        QCOMPARE(row(s, "b")->styleSheet(), DeviceRow::rowQss(true));

        // A USB row has no endpoint: the entries are cleared.
        clickRow(row(s, "usb"));
        QCOMPARE(s.selectedId(), QStringLiteral("usb"));
        QCOMPARE(ipEdit(s)->text(), QString());
        QCOMPARE(portEdit(s)->text(), QString());
        QVERIFY(connectButton(s)->isEnabled());

        // Typing a different address drops the selection, so Connect uses what was typed.
        clickRow(row(s, "b"));
        QTest::keyClick(ipEdit(s), Qt::Key_Backspace);
        QTest::keyClicks(ipEdit(s), QStringLiteral("9"));
        QCOMPARE(s.selectedId(), QString());
        QVERIFY(!row(s, "b")->isSelected());
        QCOMPARE(s.manualEndpoint(), QStringLiteral("192.168.1.29:40123"));
        QSignalSpy connectSpy(&s, &Sidebar::connectRequested);
        connectButton(s)->click();
        QCOMPARE(connectSpy.size(), 1);
        QCOMPARE(connectSpy.at(0).at(0).toString(), QStringLiteral("192.168.1.29:40123"));
        QCOMPARE(connectSpy.at(0).at(1).toBool(), false);

        // A device-list refresh while an address is typed does not re-select a row over it.
        s.setDevices({dev("a", "192.168.1.20:5555"), dev("b", "192.168.1.21:40123")});
        QCOMPARE(s.selectedId(), QString());
        QCOMPARE(s.manualEndpoint(), QStringLiteral("192.168.1.29:40123"));
        clickRow(row(s, "a"));   // a click still selects
        QCOMPARE(s.selectedId(), QStringLiteral("a"));
        QCOMPARE(s.manualEndpoint(), QStringLiteral("192.168.1.20:5555"));
    }

    void options_roundtrip()
    {
        Fonts fonts;
        Sidebar s(&fonts);
        QList<SessionOptions> emitted;
        connect(&s, &Sidebar::optionsChanged, this, [&](const SessionOptions& o) { emitted.append(o); });
        QSignalSpy wirelessSpy(&s, &Sidebar::forceWirelessChanged);

        // setOptions fills every control and does not echo optionsChanged.
        const SessionOptions o = nonDefaultOptions();
        s.setOptions(o);
        QCOMPARE(emitted.size(), 0);
        QCOMPARE(json(s.options()), json(o));
        QVERIFY(s.options() == o);
        QCOMPARE(child<QComboBox>(s, "codecCombo")->currentText(), QStringLiteral("H.265"));
        QCOMPARE(child<QSlider>(s, "bitrateSlider")->value(), 15);
        QCOMPARE(child<QLabel>(s, "bitrateValue")->text(), QStringLiteral("15 Mbps"));
        QCOMPARE(child<QComboBox>(s, "maxSizeCombo")->currentText(), QStringLiteral("720p"));
        QCOMPARE(child<QLineEdit>(s, "maxFpsEdit")->text(), QStringLiteral("60"));
        QCOMPARE(child<QComboBox>(s, "orientationCombo")->currentText(), QStringLiteral("90"));
        QCOMPARE(child<QLineEdit>(s, "cropEdit")->text(), QStringLiteral("1080:1920:0:0"));
        QVERIFY(child<QCheckBox>(s, "uhidKeyboard")->isChecked());
        for (const BoolControl& c : kBoolControls)
            QVERIFY2(child<QCheckBox>(s, c.name)->isChecked() == o.*c.field, c.name);

        // ...and back to the defaults (maxFps 0 = empty entry, orientation -1 = "Default").
        s.setOptions(SessionOptions{});
        QCOMPARE(json(s.options()), json(SessionOptions{}));
        QCOMPARE(child<QLineEdit>(s, "maxFpsEdit")->text(), QString());
        QCOMPARE(child<QComboBox>(s, "orientationCombo")->currentText(), QStringLiteral("Default"));
        QCOMPARE(child<QComboBox>(s, "maxSizeCombo")->currentText(), QStringLiteral("1080p"));

        // A size outside the list survives the round trip; 0 is "No limit".
        SessionOptions odd;
        odd.maxSize = 800;
        s.setOptions(odd);
        QCOMPARE(s.options().maxSize, 800);
        odd.maxSize = 0;
        s.setOptions(odd);
        QCOMPARE(child<QComboBox>(s, "maxSizeCombo")->currentText(), QStringLiteral("No limit"));
        QCOMPARE(s.options().maxSize, 0);
        s.setOptions(SessionOptions{});
        QCOMPARE(emitted.size(), 0);

        // Every control, changed by hand, emits optionsChanged with the new value.
        for (const BoolControl& c : kBoolControls) {
            const int before = emitted.size();
            const bool was = s.options().*c.field;
            child<QCheckBox>(s, c.name)->click();
            QVERIFY2(emitted.size() == before + 1, c.name);
            QVERIFY2(emitted.last().*c.field == !was, c.name);
            QVERIFY2(s.options().*c.field == !was, c.name);
        }
        child<QCheckBox>(s, "uhidKeyboard")->click();
        QCOMPARE(emitted.last().keyboard, SessionOptions::Keyboard::Uhid);
        child<QComboBox>(s, "codecCombo")->setCurrentIndex(2);
        QCOMPARE(emitted.last().codec, SessionOptions::Codec::AV1);
        child<QSlider>(s, "bitrateSlider")->setValue(3);
        QCOMPARE(emitted.last().bitrateMbps, 3);
        QCOMPARE(child<QLabel>(s, "bitrateValue")->text(), QStringLiteral("3 Mbps"));
        child<QComboBox>(s, "maxSizeCombo")->setCurrentIndex(5);
        QCOMPARE(emitted.last().maxSize, 2160);
        child<QComboBox>(s, "orientationCombo")->setCurrentIndex(4);
        QCOMPARE(emitted.last().orientation, 270);
        QTest::keyClicks(child<QLineEdit>(s, "maxFpsEdit"), QStringLiteral("30"));
        QCOMPARE(emitted.last().maxFps, 30);
        QTest::keyClicks(child<QLineEdit>(s, "cropEdit"), QStringLiteral("100:200:0:0"));
        QCOMPARE(emitted.last().crop, QStringLiteral("100:200:0:0"));
        QVERIFY(emitted.last() == s.options());
        QCOMPARE(wirelessSpy.size(), 0);   // not an option

        // recordPath has no control: it keeps the value from setOptions().
        SessionOptions withPath;
        withPath.recordPath = QStringLiteral("D:/x.mkv");
        s.setOptions(withPath);
        child<QCheckBox>(s, "recordEnabled")->click();
        QCOMPARE(emitted.last().recordPath, QStringLiteral("D:/x.mkv"));
        QVERIFY(emitted.last().recordEnabled);

        // Force Wireless ADB: its own signal, set without echo.
        s.setForceWireless(true);
        QVERIFY(s.forceWireless());
        QCOMPARE(wirelessSpy.size(), 0);
        child<QCheckBox>(s, "forceWireless")->click();
        QVERIFY(!s.forceWireless());
        QCOMPARE(wirelessSpy.size(), 1);
        QCOMPARE(wirelessSpy.at(0).at(0).toBool(), false);
        s.setForceWireless(false);
        QCOMPARE(wirelessSpy.size(), 1);
    }

    void device_row_labels_are_plain_text()
    {
        SidebarDevice d = dev("<b>id</b>", "<i>serial</i>");
        d.title = QStringLiteral("<b>Pixel</b>");   // a model / nickname from the device is never rich text
        DeviceRow row(d, nullptr);
        const QList<QLabel*> labels = row.findChildren<QLabel*>();
        QVERIFY(labels.size() >= 3);
        for (const QLabel* l : labels)
            QVERIFY2(l->textFormat() == Qt::PlainText, qPrintable(l->text()));
    }

    void crop_field_only_takes_w_h_x_y()
    {
        Fonts fonts;
        Sidebar s(&fonts);
        auto* crop = child<QLineEdit>(s, "cropEdit");
        QVERIFY(crop->validator());
        QTest::keyClicks(crop, QStringLiteral("1:1:0:0;reboot"));
        QCOMPARE(crop->text(), QStringLiteral("1:1:0:0"));   // the shell characters never get in
        crop->clear();
        QTest::keyClicks(crop, QStringLiteral("10:10:0 :0"));
        QCOMPARE(crop->text(), QStringLiteral("10:10:0:0"));
        QCOMPARE(s.options().crop, QStringLiteral("10:10:0:0"));
    }

    void external_only_options_say_so()
    {
        Fonts fonts;
        Sidebar s(&fonts);
        for (const char* name : {"fullscreen", "alwaysOnTop", "borderless"}) {
            const QString tip = child<QCheckBox>(s, name)->toolTip();
            QVERIFY2(tip.startsWith(QStringLiteral("External scrcpy window only")), qPrintable(QString::fromLatin1(name) + ": " + tip));
        }
        // The UHID keyboard works in tabs too (since 0.3): the tooltip says where to set the layout.
        const QString uhid = child<QCheckBox>(s, "uhidKeyboard")->toolTip();
        QVERIFY2(!uhid.contains(QStringLiteral("External scrcpy window only")) && uhid.contains(QStringLiteral("Physical keyboard")),
                 qPrintable(uhid));
        // Force Wireless works in tabs too (since Phase 4): the tooltip says how.
        const QString wireless = child<QCheckBox>(s, "forceWireless")->toolTip();
        QVERIFY2(!wireless.contains(QStringLiteral("External scrcpy window only")), qPrintable(wireless));
        QVERIFY2(wireless.contains(QStringLiteral("in tabs and external windows")) && wireless.contains(QStringLiteral("adb tcpip 5555")),
                 qPrintable(wireless));
    }

    void set_devices_keeps_selection()
    {
        Fonts fonts;
        Sidebar s(&fonts);
        s.setDevices({dev("a", "192.168.1.20:5555"), dev("b", "192.168.1.21:5555"), dev("c", "192.168.1.22:5555")});
        clickRow(row(s, "c"));
        QCOMPARE(s.selectedId(), QStringLiteral("c"));

        SidebarDevice c2 = dev("c", "192.168.1.22:5555");
        c2.title = QStringLiteral("Pixel renamed");
        c2.connected = true;
        c2.sessionColor = QColor("#38bdf8");
        s.setDevices({dev("b", "192.168.1.21:5555"), c2, dev("d", "192.168.1.23:5555", false)});
        QCOMPARE(rows(s).size(), 3);
        QCOMPARE(s.selectedId(), QStringLiteral("c"));
        QVERIFY(row(s, "c")->isSelected());
        QVERIFY(!row(s, "b")->isSelected());
        QVERIFY(!row(s, "a"));
        QCOMPARE(row(s, "c")->device().title, QStringLiteral("Pixel renamed"));
        QStringList texts;
        for (const QLabel* l : row(s, "c")->findChildren<QLabel*>())
            texts << l->text();
        QVERIFY(texts.contains(QStringLiteral("Pixel renamed")));
        QVERIFY(texts.contains(QStringLiteral("192.168.1.22:5555")));
        QCOMPARE(ipEdit(s)->text(), QStringLiteral("192.168.1.22"));

        // A kept selection does not overwrite what the user typed since.
        ipEdit(s)->setText(QStringLiteral("192.168.1.22"));
        portEdit(s)->setText(QStringLiteral("5555"));
        s.setDevices({c2});
        QCOMPARE(s.selectedId(), QStringLiteral("c"));

        // Selected id gone: the first row is selected instead.
        s.setDevices({dev("b", "192.168.1.21:5555"), dev("d", "192.168.1.23:5555")});
        QCOMPARE(s.selectedId(), QStringLiteral("b"));
        QVERIFY(row(s, "b")->isSelected());
        QCOMPARE(ipEdit(s)->text(), QStringLiteral("192.168.1.21"));
        QVERIFY(!child<QLabel>(s, "emptyLabel")->isVisibleTo(&s));

        // The selected device comes back under another id (an "ep:" record merged into its hardware
        // serial's, or a device remembered on connect): it stays selected, not the first row.
        clickRow(row(s, "d"));
        s.setDevices({dev("b", "192.168.1.21:5555"), dev("HW-D", "192.168.1.23:5555")});
        QCOMPARE(s.selectedId(), QStringLiteral("HW-D"));
        QVERIFY(row(s, "HW-D")->isSelected());
        QVERIFY(!row(s, "b")->isSelected());
        QCOMPARE(ipEdit(s)->text(), QStringLiteral("192.168.1.23"));

        // Scanning disables Detect.
        auto* detect = child<QPushButton>(s, "detectButton");
        QVERIFY(detect->isEnabled());
        s.setScanning(true);
        QVERIFY(!detect->isEnabled());
        QVERIFY(detect->text().contains(QStringLiteral("Scanning…")));
        s.setScanning(false);
        QVERIFY(detect->isEnabled());
        QVERIFY(detect->text().contains(QStringLiteral("Detect Wireless Devices")));
    }

    void f6_emits_connect_with_selected_id()
    {
        Fonts fonts;
        Sidebar s(&fonts);
        s.setDevices({dev("a", "192.168.1.20:5555"), dev("b", "192.168.1.21:5555")});
        s.show();
        s.activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(&s));
        QTRY_VERIFY(QApplication::focusWidget() && s.isAncestorOf(QApplication::focusWidget()));

        QSignalSpy connectSpy(&s, &Sidebar::connectRequested);
        QSignalSpy detectSpy(&s, &Sidebar::detectRequested);
        clickRow(row(s, "b"));
        QTest::keyClick(s.window(), Qt::Key_F6);
        QCOMPARE(connectSpy.size(), 1);
        QCOMPARE(connectSpy.at(0).at(0).toString(), QStringLiteral("b"));
        QCOMPARE(connectSpy.at(0).at(1).toBool(), false);

        child<QCheckBox>(s, "externalMode")->click();
        QVERIFY(s.externalMode());
        QTest::keyClick(s.window(), Qt::Key_F6);
        QCOMPARE(connectSpy.size(), 2);
        QCOMPARE(connectSpy.at(1).at(0).toString(), QStringLiteral("b"));
        QCOMPARE(connectSpy.at(1).at(1).toBool(), true);

        connectButton(s)->click();   // the button does the same
        QCOMPARE(connectSpy.size(), 3);
        QCOMPARE(connectSpy.at(2).at(0).toString(), QStringLiteral("b"));

        // F6 does nothing while Connect is disabled.
        s.setDevices({});
        ipEdit(s)->clear();
        QVERIFY(!connectButton(s)->isEnabled());
        QTest::keyClick(s.window(), Qt::Key_F6);
        QCOMPARE(connectSpy.size(), 3);

        // F5 = Detect, ignored while scanning.
        QTest::keyClick(s.window(), Qt::Key_F5);
        QCOMPARE(detectSpy.size(), 1);
        s.setScanning(true);
        QTest::keyClick(s.window(), Qt::Key_F5);
        QCOMPARE(detectSpy.size(), 1);
        s.setScanning(false);
        child<QPushButton>(s, "detectButton")->click();
        QCOMPARE(detectSpy.size(), 2);
    }

    void device_menu_and_screenshot()
    {
        Fonts fonts;
        Sidebar s(&fonts);
        s.setDevices({dev("a", "192.168.1.20:5555"), dev("usb", "R5CT1234ABC")});
        QSignalSpy actionSpy(&s, &Sidebar::deviceAction);
        QSignalSpy shotSpy(&s, &Sidebar::screenshotRequested);

        clickRow(row(s, "usb"));
        child<QPushButton>(s, "screenshotButton")->click();
        QCOMPARE(shotSpy.size(), 1);
        QCOMPARE(shotSpy.at(0).at(0).toString(), QStringLiteral("usb"));

        const QStringList expected{"connect", "connectExternal", "disconnect", "rename", "screenshot",
                                   "copyConnect", "tcpip", "disconnectAdb", "forget", "options"};
        std::unique_ptr<QMenu> menu(s.createDeviceMenu(QStringLiteral("a")));
        QStringList data;
        for (QAction* a : menu->actions()) {
            if (a->isSeparator())
                continue;
            QVERIFY2(!a->text().isEmpty(), qPrintable(a->data().toString()));
            data << a->data().toString();
        }
        QCOMPARE(data, expected);
        QStringList triggered;
        for (QAction* a : menu->actions()) {
            if (!a->isSeparator() && a->isEnabled()) {
                a->trigger();
                triggered << a->data().toString();
            }
        }
        QStringList enabled = expected;
        enabled.removeOne(QStringLiteral("tcpip"));        // USB only
        enabled.removeOne(QStringLiteral("disconnect"));   // no session open
        QCOMPARE(triggered, enabled);
        QCOMPARE(actionSpy.size(), enabled.size());
        for (int i = 0; i < enabled.size(); ++i) {
            QCOMPARE(actionSpy.at(i).at(0).toString(), QStringLiteral("a"));
            QCOMPARE(actionSpy.at(i).at(1).toString(), enabled.at(i));
        }

        // Wireless-only and USB-only actions follow the serial.
        auto find = [](QMenu* m, const QString& action) {
            for (QAction* a : m->actions()) {
                if (a->data().toString() == action)
                    return a;
            }
            return static_cast<QAction*>(nullptr);
        };
        QVERIFY(find(menu.get(), "copyConnect")->isEnabled());
        QVERIFY(!find(menu.get(), "tcpip")->isEnabled());
        std::unique_ptr<QMenu> usbMenu(s.createDeviceMenu(QStringLiteral("usb")));
        QVERIFY(!find(usbMenu.get(), "copyConnect")->isEnabled());
        QVERIFY(find(usbMenu.get(), "tcpip")->isEnabled());
        find(usbMenu.get(), "tcpip")->trigger();
        QCOMPARE(actionSpy.last().at(0).toString(), QStringLiteral("usb"));
        QCOMPARE(actionSpy.last().at(1).toString(), QStringLiteral("tcpip"));

        // The switch runs `adb -s <usb serial> tcpip`: an offline device has no USB transport.
        s.setDevices({dev("a", "192.168.1.20:5555"), dev("usb", "R5CT1234ABC", false)});
        std::unique_ptr<QMenu> offlineMenu(s.createDeviceMenu(QStringLiteral("usb")));
        QVERIFY(!find(offlineMenu.get(), "tcpip")->isEnabled());
        // A paired phone adb auto-connected over mDNS is on Wi-Fi already: `adb tcpip` would drop it.
        s.setDevices({dev("mdns", "adb-2B141FDH2004G3-AbCdEf._adb-tls-connect._tcp")});
        std::unique_ptr<QMenu> mdnsMenu(s.createDeviceMenu(QStringLiteral("mdns")));
        QVERIFY(!find(mdnsMenu.get(), "tcpip")->isEnabled());
        s.setDevices({dev("a", "192.168.1.20:5555"), dev("usb", "R5CT1234ABC")});

        // "Disconnect" is live only while the device has a session.
        QVERIFY(!find(usbMenu.get(), "disconnect")->isEnabled());
        sp::ui::SidebarDevice live = dev("a", "192.168.1.20:5555");
        live.connected = true;
        s.setDevices({live, dev("usb", "R5CT1234ABC")});
        std::unique_ptr<QMenu> liveMenu(s.createDeviceMenu(QStringLiteral("a")));
        QVERIFY(find(liveMenu.get(), "disconnect")->isEnabled());
        find(liveMenu.get(), "disconnect")->trigger();
        QCOMPARE(actionSpy.last().at(0).toString(), QStringLiteral("a"));
        QCOMPARE(actionSpy.last().at(1).toString(), QStringLiteral("disconnect"));
    }

    void settings_button_at_the_bottom()
    {
        Fonts fonts;
        Sidebar s(&fonts);
        QSignalSpy spy(&s, &Sidebar::settingsRequested);
        QPushButton* button = s.settingsButton();
        QVERIFY(button);
        QCOMPARE(button->text(), QStringLiteral("⚙  Settings…"));
        button->click();
        QCOMPARE(spy.size(), 1);
        // In the scrolling column, under Connect.
        QPushButton* connectBtn = connectButton(s);
        QLayout* column = connectBtn->parentWidget()->layout();
        QVERIFY(column && button->parentWidget() == connectBtn->parentWidget());
        QVERIFY(column->indexOf(button) > column->indexOf(connectBtn));
    }

    void layout_button_above_stay_awake()
    {
        Fonts fonts;
        Sidebar s(&fonts);
        auto* button = child<QPushButton>(s, "layoutButton");
        QVERIFY(button);
        QCOMPARE(button->text(), QStringLiteral("Layout…"));
        QSignalSpy spy(&s, &Sidebar::layoutRequested);
        button->click();
        QCOMPARE(spy.size(), 1);
        auto* stayAwake = child<QCheckBox>(s, "stayAwake");
        QLayout* column = button->parentWidget()->layout();
        QVERIFY(column && stayAwake->parentWidget() == button->parentWidget());
        QCOMPARE(column->indexOf(button) + 1, column->indexOf(stayAwake));
        auto* heading = qobject_cast<QLabel*>(column->itemAt(column->indexOf(button) - 1)->widget());
        QVERIFY(heading);
        QCOMPARE(heading->text(), QStringLiteral("SCRCPY OPTIONS"));
        // Force Wireless still closes the check boxes.
        QCOMPARE(column->indexOf(child<QCheckBox>(s, "forceWireless")), column->indexOf(child<QCheckBox>(s, "powerOffOnClose")) + 1);
        QVERIFY(button->toolTip().contains(QStringLiteral("single pane")));
        s.setDualPane(true);
        QVERIFY(button->toolTip().contains(QStringLiteral("dual pane")));
    }

    // ── SettingsDialog ──────────────────────────────────────────────────────
    // The UI FONT colour only coloured the old header title: no picker, and the dialog leaves the
    // saved value alone (OK and Reset to Defaults included).
    void settings_dialog_has_no_ui_font_colour()
    {
        QTemporaryDir dir;
        Settings live(dir.filePath(QStringLiteral("settings.json")));
        live.uiFontColor = QStringLiteral("#FF0000");
        Fonts fonts;
        SettingsDialog dlg(&live, &fonts);
        QVERIFY(!dlg.findChild<QPushButton*>(QStringLiteral("uiFontColor")));
        QVERIFY(dlg.findChild<QPushButton*>(QStringLiteral("logFontColor")));
        child<QPushButton>(dlg, "ghost")->click();   // Reset to Defaults
        clickOk(dlg);
        QCOMPARE(live.uiFontColor, QStringLiteral("#FF0000"));
        Settings reloaded(dir.filePath(QStringLiteral("settings.json")));
        QVERIFY(reloaded.load());
        QCOMPARE(reloaded.uiFontColor, QStringLiteral("#FF0000"));
    }

    void settings_dialog_cancel_reverts_fonts()
    {
        QTemporaryDir dir;
        Settings live(dir.filePath(QStringLiteral("settings.json")));
        const QJsonObject before = live.toJson();
        Fonts fonts;
        fonts.apply(live);
        QCOMPARE(fonts.font(QStringLiteral("ui")).pointSize(), 9);

        SettingsDialog dlg(&live, &fonts);
        QList<QJsonObject> previews;
        connect(&dlg, &SettingsDialog::previewChanged, this,
                [&](const Settings& c) { previews.append(c.toJson()); });

        child<QSlider>(dlg, "uiFontSize")->setValue(14);
        QCOMPARE(previews.size(), 1);
        QCOMPARE(previews.last().value("uiFontSize").toInt(), 14);
        QCOMPARE(child<QLabel>(dlg, "uiFontSizeValue")->text(), QStringLiteral("14"));
        QCOMPARE(fonts.font(QStringLiteral("ui")).pointSize(), 14);   // live preview
        QCOMPARE(fonts.font(QStringLiteral("title")).pointSize(), 14);
        child<QSlider>(dlg, "logFontSize")->setValue(16);
        QCOMPARE(previews.last().value("logFontSize").toInt(), 16);
        QCOMPARE(fonts.font(QStringLiteral("log")).pointSize(), 16);
        child<QFontComboBox>(dlg, "logFontFamily")->setCurrentFont(QFont(otherFamily()));
        QCOMPARE(previews.last().value("logFontFamily").toString(), otherFamily());
        child<QCheckBox>(dlg, "wordWrap")->click();
        QCOMPARE(previews.last().value("wordWrap").toBool(), false);
        QCOMPARE(previews.size(), 4);
        QCOMPARE(live.toJson(), before);   // nothing reaches the live settings before OK

        QSignalSpy changedSpy(&live, &Settings::changed);
        child<QPushButton>(dlg, "cancelButton")->click();
        QCOMPARE(dlg.result(), int(QDialog::Rejected));
        QCOMPARE(previews.size(), 5);
        QCOMPARE(previews.last(), before);   // the original values, re-applied
        QCOMPARE(fonts.font(QStringLiteral("ui")).pointSize(), 9);
        QCOMPARE(fonts.font(QStringLiteral("log")).pointSize(), 9);
        QCOMPARE(fonts.font(QStringLiteral("log")).family(), QStringLiteral("Consolas"));
        QCOMPARE(live.toJson(), before);
        QCOMPARE(changedSpy.size(), 0);
        QVERIFY(!QFile::exists(live.filePath()));   // never saved

        // Escape reverts the same way.
        SettingsDialog dlg2(&live, &fonts);
        QList<QJsonObject> previews2;
        connect(&dlg2, &SettingsDialog::previewChanged, this,
                [&](const Settings& c) { previews2.append(c.toJson()); });
        child<QSlider>(dlg2, "uiFontSize")->setValue(20);
        QTest::keyClick(&dlg2, Qt::Key_Escape);
        QCOMPARE(dlg2.result(), int(QDialog::Rejected));
        QCOMPARE(previews2.size(), 2);
        QCOMPARE(previews2.last().value("uiFontSize").toInt(), 9);
        QCOMPARE(fonts.font(QStringLiteral("ui")).pointSize(), 9);
        QCOMPARE(live.toJson(), before);
    }

    void settings_dialog_applies_fonts_only_when_a_font_field_changes()
    {
        QTemporaryDir dir;
        Settings live(dir.filePath(QStringLiteral("settings.json")));
        Fonts fonts;
        fonts.apply(live);
        QLabel probe;
        fonts.reg(&probe, QStringLiteral("ui"));
        const QFont marker(QStringLiteral("Courier New"), 19);

        SettingsDialog dlg(&live, &fonts);
        QList<QJsonObject> previews;
        connect(&dlg, &SettingsDialog::previewChanged, this,
                [&](const Settings& c) { previews.append(c.toJson()); });

        // Typing a path or toggling a checkbox previews, but does not re-apply every font.
        probe.setFont(marker);
        QTest::keyClicks(child<QLineEdit>(dlg, "adbPathOverride"), QStringLiteral("C:/adb.exe"));
        child<QCheckBox>(dlg, "wordWrap")->click();
        QCOMPARE(previews.size(), 11);   // 10 keystrokes + the checkbox
        QCOMPARE(probe.font().pointSize(), 19);

        // A font field change applies them.
        child<QSlider>(dlg, "uiFontSize")->setValue(13);
        QCOMPARE(probe.font().pointSize(), 13);

        // Cancel reverts the fonts once (a font field differs from the original).
        probe.setFont(marker);
        child<QPushButton>(dlg, "cancelButton")->click();
        QCOMPARE(probe.font().pointSize(), 9);
    }

    void settings_dialog_ok_keeps_non_font_fields()
    {
        QTemporaryDir dir;
        Settings live(dir.filePath(QStringLiteral("settings.json")));
        SessionOptions opts;
        opts.bitrateMbps = 15;
        opts.crop = QStringLiteral("10:10:0:0");
        live.defaultOptions = opts;
        live.windowGeometry = QByteArray("geometry-1");
        live.splitterState = QByteArray("splitter-1");
        Fonts fonts;

        SettingsDialog dlg(&live, &fonts);
        QCOMPARE(child<QLineEdit>(dlg, "adbPathOverride")->text(), QString());
        QVERIFY(child<QCheckBox>(dlg, "restartAdbOnLaunch")->isChecked());
        QVERIFY(child<QCheckBox>(dlg, "minimizeToTray")->isChecked());
        QList<QJsonObject> previews;
        connect(&dlg, &SettingsDialog::previewChanged, this,
                [&](const Settings& c) { previews.append(c.toJson()); });

        // The sidebar and the window keep writing to the live settings while the dialog is open.
        live.defaultOptions.bitrateMbps = 17;
        live.windowGeometry = QByteArray("geometry-2");
        live.splitterState = QByteArray("splitter-2");
        live.forceWirelessAdb = false;

        child<QSlider>(dlg, "uiFontSize")->setValue(12);
        child<QFontComboBox>(dlg, "uiFontFamily")->setCurrentFont(QFont(otherFamily()));
        child<QCheckBox>(dlg, "wordWrap")->click();
        QTest::keyClicks(child<QLineEdit>(dlg, "adbPathOverride"), QStringLiteral("C:/tools/adb.exe"));
        QCOMPARE(previews.last().value("adbPathOverride").toString(), QStringLiteral("C:/tools/adb.exe"));
        child<QLineEdit>(dlg, "scrcpyPathOverride")->setText(QStringLiteral("C:/tools/scrcpy.exe"));
        child<QLineEdit>(dlg, "screenshotDir")->setText(QStringLiteral("D:/shots"));
        child<QLineEdit>(dlg, "recordDir")->setText(QStringLiteral("D:/recs"));
        child<QCheckBox>(dlg, "restartAdbOnLaunch")->click();
        QCOMPARE(previews.last().value("restartAdbOnLaunch").toBool(), false);
        child<QCheckBox>(dlg, "minimizeToTray")->click();
        QCOMPARE(previews.last().value("minimizeToTray").toBool(), false);

        QSignalSpy changedSpy(&live, &Settings::changed);
        clickOk(dlg);
        QCOMPARE(dlg.result(), int(QDialog::Accepted));
        QCOMPARE(changedSpy.size(), 1);

        QCOMPARE(live.uiFontSize, 12);
        QCOMPARE(live.uiFontFamily, otherFamily());
        QCOMPARE(live.wordWrap, false);
        QCOMPARE(live.adbPathOverride, QStringLiteral("C:/tools/adb.exe"));
        QCOMPARE(live.scrcpyPathOverride, QStringLiteral("C:/tools/scrcpy.exe"));
        QCOMPARE(live.screenshotDir, QStringLiteral("D:/shots"));
        QCOMPARE(live.recordDir, QStringLiteral("D:/recs"));
        QCOMPARE(live.restartAdbOnLaunch, false);
        QCOMPARE(live.minimizeToTray, false);
        // Untouched: the values the rest of the app wrote, not the dialog's snapshot.
        QCOMPARE(live.defaultOptions.bitrateMbps, 17);
        QCOMPARE(live.defaultOptions.crop, QStringLiteral("10:10:0:0"));
        QCOMPARE(live.windowGeometry, QByteArray("geometry-2"));
        QCOMPARE(live.splitterState, QByteArray("splitter-2"));
        QCOMPARE(live.forceWirelessAdb, false);

        // Saved to disk.
        Settings reloaded(live.filePath());
        QVERIFY(reloaded.load());
        QCOMPARE(reloaded.toJson(), live.toJson());
        QCOMPARE(prefsOf(reloaded).value("uiFontFamily").toString(), otherFamily());
    }

    void settings_dialog_reset_restores_defaults()
    {
        QTemporaryDir dir;
        Settings live(dir.filePath(QStringLiteral("settings.json")));
        live.uiFontSize = 18;
        live.logFontColor = QStringLiteral("#FF0000");
        live.wordWrap = false;
        live.adbPathOverride = QStringLiteral("C:/adb.exe");
        live.minimizeToTray = false;
        Fonts fonts;
        SettingsDialog dlg(&live, &fonts);
        QCOMPARE(child<QSlider>(dlg, "uiFontSize")->value(), 18);
        QCOMPARE(child<QPushButton>(dlg, "logFontColor")->text(), QStringLiteral("#FF0000"));
        QList<QJsonObject> previews;
        connect(&dlg, &SettingsDialog::previewChanged, this,
                [&](const Settings& c) { previews.append(c.toJson()); });

        child<QPushButton>(dlg, "ghost")->click();   // Reset to Defaults
        QCOMPARE(previews.size(), 1);   // one preview, not one per widget
        const Settings defaults{QString()};
        QCOMPARE(prefsOf(dlg.candidate()), prefsOf(defaults));
        QCOMPARE(child<QSlider>(dlg, "uiFontSize")->value(), defaults.uiFontSize);
        QCOMPARE(child<QLabel>(dlg, "uiFontSizeValue")->text(), QString::number(defaults.uiFontSize));
        QCOMPARE(child<QPushButton>(dlg, "logFontColor")->text(), defaults.logFontColor);
        QVERIFY(child<QCheckBox>(dlg, "wordWrap")->isChecked());
        QCOMPARE(child<QLineEdit>(dlg, "adbPathOverride")->text(), QString());
        QVERIFY(child<QCheckBox>(dlg, "minimizeToTray")->isChecked());
        QCOMPARE(live.uiFontSize, 18);   // still only a preview
        dlg.reject();
    }

private:
    static void clickOk(SettingsDialog& dlg)
    {
        child<QPushButton>(dlg, "primary")->click();   // OK
    }
};

QTEST_MAIN(SidebarTest)
#include "sidebar_test.moc"
