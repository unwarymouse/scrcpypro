#include "sp/ui/Sidebar.h"

#include "sp/adb/AdbParse.h"
#include "sp/ui/Fonts.h"
#include "sp/ui/OptionsPanel.h"
#include "sp/ui/Theme.h"

#include <QAction>
#include <QCheckBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QPointer>
#include <QPushButton>
#include <QRegularExpression>
#include <QRegularExpressionValidator>
#include <QScrollArea>
#include <QShortcut>
#include <QSignalBlocker>
#include <QVBoxLayout>

#include <utility>

namespace sp::ui {

namespace {

const char* const kDetectText = "⟳  Detect Wireless Devices";
const char* const kScanningText = "⟳  Scanning…";
const char* const kDefaultPort = "5555";

// "host:port" -> {host, port}; anything else (USB serials, mDNS names) -> false.
bool splitEndpoint(const QString& endpoint, QString* host, QString* port)
{
    static const QRegularExpression re(QStringLiteral(R"(^([^:\s]+):(\d{1,5})$)"));
    const QRegularExpressionMatch m = re.match(endpoint);
    if (!m.hasMatch()) {
        host->clear();
        port->clear();
        return false;
    }
    *host = m.captured(1);
    *port = m.captured(2);
    return true;
}

bool isEndpoint(const QString& serial)
{
    QString host, port;
    return splitEndpoint(serial, &host, &port);
}

// The column is a fixed 300 px: a check box whose label is wider is clipped at the edge instead of
// widening the scroll area's content past the viewport (which hid the port entry, the bitrate
// value and the row badges).
void clipWidth(QWidget* w)
{
    QSizePolicy p = w->sizePolicy();
    p.setHorizontalPolicy(QSizePolicy::Ignored);
    w->setSizePolicy(p);
}

QString mutedQss(const char* color)
{
    return QStringLiteral("color: %1; background: transparent;").arg(QLatin1String(color));
}

} // namespace

Sidebar::Sidebar(Fonts* fonts, QWidget* parent)
    : QFrame(parent)
    , m_fonts(fonts)
{
    build();
    updateButtons();

    // Window-wide like the Python launcher's: they fire wherever the focus is in the sidebar's
    // window (console, session tabs, ...). The main window must not bind F5/F6 itself.
    auto* f5 = new QShortcut(QKeySequence(Qt::Key_F5), this);
    f5->setContext(Qt::WindowShortcut);
    connect(f5, &QShortcut::activated, this, &Sidebar::triggerDetect);
    auto* f6 = new QShortcut(QKeySequence(Qt::Key_F6), this);
    f6->setContext(Qt::WindowShortcut);
    connect(f6, &QShortcut::activated, this, &Sidebar::triggerConnect);
}

void Sidebar::build()
{
    setObjectName(QStringLiteral("panel"));
    setFixedWidth(300);
    auto* v = new QVBoxLayout(this);
    v->setContentsMargins(12, 10, 12, 12);
    v->setSpacing(6);

    // Detect button pinned above the scroll area.
    m_detect = new QPushButton(QString::fromUtf8(kDetectText), this);
    m_detect->setObjectName(QStringLiteral("detectButton"));
    m_detect->setToolTip(QStringLiteral("Detect wireless devices (F5)"));
    if (m_fonts)
        m_fonts->reg(m_detect, QStringLiteral("ui"));
    m_detect->setMinimumHeight(34);
    connect(m_detect, &QPushButton::clicked, this, &Sidebar::detectRequested);
    v->addWidget(m_detect);

    auto* scroll = new QScrollArea(this);
    scroll->setWidgetResizable(true);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    auto* content = new QWidget;
    scroll->setWidget(content);
    v->addWidget(scroll, 1);

    auto* col = new QVBoxLayout(content);
    col->setContentsMargins(0, 0, 6, 0);
    col->setSpacing(2);

    auto sec = [&](const QString& text) {
        auto* lbl = new QLabel(text, content);
        if (m_fonts)
            m_fonts->reg(lbl, QStringLiteral("label"));
        lbl->setStyleSheet(mutedQss(theme::kMuted));
        col->addSpacing(8);
        col->addWidget(lbl);
    };
    auto div = [&] {
        auto* d = new QFrame(content);
        d->setObjectName(QStringLiteral("divider"));
        d->setFixedHeight(1);
        col->addSpacing(6);
        col->addWidget(d);
    };

    // DEVICES
    sec(QStringLiteral("DEVICES"));
    auto* card = new QFrame(content);
    card->setObjectName(QStringLiteral("card"));
    m_deviceLayout = new QVBoxLayout(card);
    m_deviceLayout->setContentsMargins(4, 4, 4, 4);
    m_deviceLayout->setSpacing(3);
    m_emptyLabel = new QLabel(QStringLiteral("No devices found"), card);
    m_emptyLabel->setObjectName(QStringLiteral("emptyLabel"));
    if (m_fonts)
        m_fonts->reg(m_emptyLabel, QStringLiteral("ui_sm"));
    m_emptyLabel->setStyleSheet(mutedQss(theme::kMuted));
    m_emptyLabel->setAlignment(Qt::AlignCenter);
    m_deviceLayout->addWidget(m_emptyLabel);
    col->addWidget(card);

    // Screenshot acts on the selected device (adb screencap, no mirror needed).
    m_screenshot = new QPushButton(QStringLiteral("📷  Screenshot"), content);
    m_screenshot->setObjectName(QStringLiteral("screenshotButton"));
    if (m_fonts)
        m_fonts->reg(m_screenshot, QStringLiteral("ui_sm"));
    connect(m_screenshot, &QPushButton::clicked, this, [this] {
        if (!m_selectedId.isEmpty())
            emit screenshotRequested(m_selectedId);
    });
    col->addSpacing(4);
    col->addWidget(m_screenshot);

    // MANUAL CONNECTION
    sec(QStringLiteral("MANUAL CONNECTION"));
    auto* ipRow = new QWidget(content);
    auto* ipH = new QHBoxLayout(ipRow);
    ipH->setContentsMargins(0, 0, 0, 0);
    ipH->setSpacing(6);
    m_ip = new QLineEdit(ipRow);
    m_ip->setObjectName(QStringLiteral("ipEdit"));
    m_ip->setAccessibleName(QStringLiteral("IP address"));
    m_ip->setPlaceholderText(QStringLiteral("192.168.x.x"));
    if (m_fonts)
        m_fonts->reg(m_ip, QStringLiteral("ui"));
    m_ip->setMinimumHeight(32);
    m_port = new QLineEdit(ipRow);
    m_port->setObjectName(QStringLiteral("portEdit"));
    m_port->setAccessibleName(QStringLiteral("Port"));
    m_port->setPlaceholderText(QString::fromLatin1(kDefaultPort));
    m_port->setValidator(new QRegularExpressionValidator(QRegularExpression(QStringLiteral(R"(\d{0,5})")), m_port));
    m_port->setFixedWidth(64);
    if (m_fonts)
        m_fonts->reg(m_port, QStringLiteral("ui"));
    m_port->setMinimumHeight(32);
    for (QLineEdit* e : {m_ip, m_port}) {
        connect(e, &QLineEdit::textChanged, this, &Sidebar::updateButtons);
        connect(e, &QLineEdit::textEdited, this, &Sidebar::onEntryEdited);
    }
    ipH->addWidget(m_ip, 1);
    ipH->addWidget(m_port);
    col->addWidget(ipRow);

    // Android 11+ wireless debugging: pair with a code (PairDialog, opened by the controller).
    m_pair = new QPushButton(QStringLiteral("Pair new device…"), content);
    m_pair->setObjectName(QStringLiteral("ghost"));
    m_pair->setToolTip(QStringLiteral("Pair an Android 11+ phone over Wi-Fi with a pairing code"));
    if (m_fonts)
        m_fonts->reg(m_pair, QStringLiteral("ui_sm"));
    connect(m_pair, &QPushButton::clicked, this, &Sidebar::pairRequested);
    col->addSpacing(4);
    col->addWidget(m_pair);

    div();

    // SCRCPY OPTIONS, WINDOW & INPUT, CAPTURE & RELIABILITY (shared with DeviceOptionsDialog).
    m_options = new OptionsPanel(m_fonts, content);
    m_options->setObjectName(QStringLiteral("optionsPanel"));
    connect(m_options, &OptionsPanel::optionsChanged, this, &Sidebar::optionsChanged);

    // Single or dual pane tabs (LayoutDialog, opened by the controller).
    m_layoutButton = new QPushButton(QStringLiteral("Layout…"), content);
    m_layoutButton->setObjectName(QStringLiteral("layoutButton"));
    if (m_fonts)
        m_fonts->reg(m_layoutButton, QStringLiteral("ui_sm"));
    connect(m_layoutButton, &QPushButton::clicked, this, &Sidebar::layoutRequested);
    m_options->addScrcpyTopWidget(m_layoutButton);
    setDualPane(false);

    // Not a SessionOptions field, but it sits with the SCRCPY OPTIONS check boxes.
    m_forceWireless = new QCheckBox(QStringLiteral("Force Wireless ADB (free USB for Godot)"), content);
    m_forceWireless->setObjectName(QStringLiteral("forceWireless"));
    m_forceWireless->setToolTip(QStringLiteral("%1: a device on USB is mirrored over Wi-Fi, in tabs and external "
                                               "windows (adb tcpip 5555, then adb connect <its Wi-Fi IP>:5555); "
                                               "without a Wi-Fi address it mirrors over USB")
                                    .arg(m_forceWireless->text()));
    clipWidth(m_forceWireless);
    if (m_fonts)
        m_fonts->reg(m_forceWireless, QStringLiteral("ui_sm"));
    connect(m_forceWireless, &QCheckBox::toggled, this, &Sidebar::forceWirelessChanged);
    m_options->addScrcpyOptionWidget(m_forceWireless);
    col->addWidget(m_options);

    div();

    m_externalMode = new QCheckBox(QStringLiteral("Open in external scrcpy window"), content);
    m_externalMode->setObjectName(QStringLiteral("externalMode"));
    clipWidth(m_externalMode);
    if (m_fonts)
        m_fonts->reg(m_externalMode, QStringLiteral("ui_sm"));
    col->addSpacing(4);
    col->addWidget(m_externalMode);

    // Connect button
    m_connect = new QPushButton(QStringLiteral("▶  Connect"), content);
    m_connect->setObjectName(QStringLiteral("primary"));
    m_connect->setToolTip(QStringLiteral("Connect (F6)"));
    if (m_fonts)
        m_fonts->reg(m_connect, QStringLiteral("ui_bold"));
    m_connect->setMinimumHeight(38);
    m_connect->setEnabled(false);
    connect(m_connect, &QPushButton::clicked, this, [this] {
        const QString target = m_selectedId.isEmpty() ? manualEndpoint() : m_selectedId;
        if (!target.isEmpty())
            emit connectRequested(target, externalMode());
    });
    col->addSpacing(8);
    col->addWidget(m_connect);

    // The Settings dialog (fonts, paths, behaviour), opened by the controller.
    m_settings = new QPushButton(QStringLiteral("⚙  Settings…"), content);
    m_settings->setObjectName(QStringLiteral("ghost"));
    m_settings->setAccessibleName(QStringLiteral("Settings"));
    m_settings->setToolTip(QStringLiteral("Fonts, paths and behaviour"));
    if (m_fonts)
        m_fonts->reg(m_settings, QStringLiteral("ui_sm"));
    connect(m_settings, &QPushButton::clicked, this, &Sidebar::settingsRequested);
    col->addSpacing(4);
    col->addWidget(m_settings);
    col->addStretch(1);
}

void Sidebar::setDevices(const QList<SidebarDevice>& devices)
{
    // Detach now (findChildren and the layout forget them at once), delete later.
    for (DeviceRow* r : std::as_const(m_rows)) {
        m_deviceLayout->removeWidget(r);
        r->hide();
        r->setParent(nullptr);
        r->deleteLater();
    }
    m_rows.clear();
    // The selected device may come back under another id: an "ep:" record merged into its hardware
    // serial's, or a listed device remembered on connect. It is still the row on the same serial.
    const SidebarDevice* was = device(m_selectedId);
    const QString wasSerial = was ? was->serialOrEndpoint : QString();
    m_devices = devices;
    if (!device(m_selectedId) && !wasSerial.isEmpty()) {
        for (const SidebarDevice& d : devices) {
            if (d.serialOrEndpoint == wasSerial) {
                m_selectedId = d.id;
                break;
            }
        }
    }

    QWidget* card = m_deviceLayout->parentWidget();
    for (const SidebarDevice& d : devices) {
        auto* r = new DeviceRow(d, m_fonts, card);
        connect(r, &DeviceRow::clicked, this, &Sidebar::selectDevice);
        // Queued: the menu (and whatever its actions trigger, such as another setDevices()) then
        // runs with no row method on the stack.
        connect(r, &DeviceRow::menuRequested, this, &Sidebar::showDeviceMenu, Qt::QueuedConnection);
        m_deviceLayout->addWidget(r);
        m_rows.append(r);
    }
    m_emptyLabel->setVisible(devices.isEmpty());

    const bool manualMode = m_selectedId.isEmpty() && !m_ip->text().trimmed().isEmpty();
    if (device(m_selectedId)) {
        for (DeviceRow* r : std::as_const(m_rows))
            r->setSelected(r->id() == m_selectedId);
    } else if (!devices.isEmpty() && !manualMode) {
        selectDevice(devices.first().id);   // refills the entries
    } else {
        m_selectedId.clear();   // nothing to select, or the user is typing an address
    }
    updateButtons();
}

void Sidebar::setScanning(bool scanning)
{
    m_detect->setEnabled(!scanning);
    m_detect->setText(QString::fromUtf8(scanning ? kScanningText : kDetectText));
}

QString Sidebar::selectedId() const
{
    return m_selectedId;
}

QString Sidebar::manualEndpoint() const
{
    const auto validPort = [](const QString& port) {
        bool ok = false;
        const int n = port.toInt(&ok);
        return ok && n >= 1 && n <= 65535;
    };
    const QString ip = m_ip->text().trimmed();
    if (ip.isEmpty())
        return {};
    if (ip.contains(QLatin1Char(':')))   // a whole "ip:port" typed into the IP entry
        return validPort(ip.section(QLatin1Char(':'), -1)) ? ip : QString();
    const QString port = m_port->text().trimmed();
    if (port.isEmpty())
        return ip + QLatin1Char(':') + QString::fromLatin1(kDefaultPort);
    return validPort(port) ? ip + QLatin1Char(':') + QString::number(port.toInt()) : QString();
}

SessionOptions Sidebar::options() const
{
    return m_options->options();
}

void Sidebar::setOptions(const SessionOptions& o)
{
    m_options->setOptions(o);
}

bool Sidebar::forceWireless() const
{
    return m_forceWireless->isChecked();
}

void Sidebar::setForceWireless(bool on)
{
    const QSignalBlocker block(m_forceWireless);
    m_forceWireless->setChecked(on);
}

void Sidebar::setDualPane(bool on)
{
    m_layoutButton->setToolTip(on ? QStringLiteral("Now: dual pane, two phones side by side in one tab")
                                  : QStringLiteral("Now: single pane, one phone per tab"));
}

bool Sidebar::externalMode() const
{
    return m_externalMode->isChecked();
}

QMenu* Sidebar::createDeviceMenu(const QString& id, QWidget* parent)
{
    const SidebarDevice* d = device(id);
    const bool wireless = d && isEndpoint(d->serialOrEndpoint);
    // Also an mDNS serial (a paired phone adb connected by itself): on Wi-Fi, no USB transport.
    adbparse::DeviceEntry entry;
    entry.serial = d ? d->serialOrEndpoint : QString();
    const bool onWifi = entry.isWireless();

    auto* menu = new QMenu(parent);
    auto add = [&](const QString& text, const char* action, bool enabled = true) {
        QAction* a = menu->addAction(text);
        a->setData(QString::fromLatin1(action));
        a->setEnabled(enabled);
        connect(a, &QAction::triggered, this, [this, id, action] { emit deviceAction(id, QString::fromLatin1(action)); });
    };
    add(QStringLiteral("Connect"), "connect");
    add(QStringLiteral("Connect in external window"), "connectExternal");
    add(QStringLiteral("Disconnect"), "disconnect", d && d->connected);   // stops the session / a reconnect loop
    add(QStringLiteral("Rename…"), "rename");
    menu->addSeparator();
    add(QStringLiteral("Take Screenshot…"), "screenshot");
    add(QStringLiteral("Copy 'adb connect' command"), "copyConnect", wireless);
    add(QStringLiteral("Switch USB → Wi-Fi (adb tcpip)"), "tcpip", d && d->online && !onWifi);   // needs the USB transport
    menu->addSeparator();
    add(QStringLiteral("Disconnect ADB"), "disconnectAdb");
    add(QStringLiteral("Forget device"), "forget");
    menu->addSeparator();
    add(QStringLiteral("Options override…"), "options");
    return menu;
}

void Sidebar::triggerDetect()
{
    if (m_detect->isEnabled())
        m_detect->click();
}

void Sidebar::triggerConnect()
{
    // _hotkey_connect: ignored while Connect is disabled (no device selected, no IP typed).
    if (m_connect->isEnabled())
        m_connect->click();
}

void Sidebar::selectDevice(const QString& id)
{
    // Guard against a stale id (the list may have been rebuilt since the row was created).
    const SidebarDevice* d = device(id);
    if (!d)
        return;
    m_selectedId = id;
    for (DeviceRow* r : std::as_const(m_rows))
        r->setSelected(r->id() == id);
    QString host, port;   // stay empty for a USB serial: no endpoint to show
    splitEndpoint(d->serialOrEndpoint, &host, &port);
    m_ip->setText(host);
    m_port->setText(port);
    updateButtons();
}

void Sidebar::onEntryEdited()
{
    // Typing an address other than the selected row's turns the selection off, so Connect/F6
    // use what was typed.
    if (m_selectedId.isEmpty())
        return;
    const SidebarDevice* d = device(m_selectedId);
    if (d && manualEndpoint() == d->serialOrEndpoint)
        return;
    m_selectedId.clear();
    for (DeviceRow* r : std::as_const(m_rows))
        r->setSelected(false);
    updateButtons();
}

void Sidebar::updateButtons()
{
    m_connect->setEnabled(!m_selectedId.isEmpty() || !manualEndpoint().isEmpty());
    m_screenshot->setEnabled(!m_selectedId.isEmpty());
}

void Sidebar::showDeviceMenu(const QString& id, const QPoint& globalPos)
{
    // QPointer: the menu is a child of the sidebar, which could go away while exec() spins.
    QPointer<QMenu> menu = createDeviceMenu(id, this);
    menu->exec(globalPos);
    delete menu.data();
}

const SidebarDevice* Sidebar::device(const QString& id) const
{
    if (id.isEmpty())
        return nullptr;
    for (const SidebarDevice& d : m_devices) {
        if (d.id == id)
            return &d;
    }
    return nullptr;
}

} // namespace sp::ui
