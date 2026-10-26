#include "sp/ui/Sidebar.h"

#include "sp/ui/Fonts.h"
#include "sp/ui/Theme.h"

#include <QAction>
#include <QCheckBox>
#include <QComboBox>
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
#include <QSlider>
#include <QVBoxLayout>

#include <algorithm>

namespace sp::ui {

namespace {

const char* const kDetectText = "⟳  Detect Wireless Devices";
const char* const kScanningText = "⟳  Scanning…";
const char* const kDefaultPort = "5555";
constexpr int kStandardMaxSizes = 6;   // "No limit" .. "2160p"; a custom size is appended after them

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
    setOptions(SessionOptions{});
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

    // SCRCPY OPTIONS
    sec(QStringLiteral("SCRCPY OPTIONS"));
    m_stayAwake = addCheck(col, QStringLiteral("stayAwake"), QStringLiteral("Stay Awake"));
    m_showTouches = addCheck(col, QStringLiteral("showTouches"), QStringLiteral("Show Touches"));
    m_turnScreenOff = addCheck(col, QStringLiteral("turnScreenOff"), QStringLiteral("Turn Screen Off"));
    m_clipboardAutosync = addCheck(col, QStringLiteral("clipboardAutosync"), QStringLiteral("Clipboard Sync"));
    m_powerOffOnClose = addCheck(col, QStringLiteral("powerOffOnClose"), QStringLiteral("Power Off Device on Close"));

    m_forceWireless = new QCheckBox(QStringLiteral("Force Wireless ADB (free USB for Godot)"), content);
    m_forceWireless->setObjectName(QStringLiteral("forceWireless"));
    m_forceWireless->setToolTip(QStringLiteral("External scrcpy window only (in-app tabs use the device's current "
                                               "transport): %1").arg(m_forceWireless->text()));
    clipWidth(m_forceWireless);
    if (m_fonts)
        m_fonts->reg(m_forceWireless, QStringLiteral("ui_sm"));
    connect(m_forceWireless, &QCheckBox::toggled, this, &Sidebar::forceWirelessChanged);
    col->addWidget(m_forceWireless);

    // Bitrate slider
    auto* brRow = new QWidget(content);
    auto* brH = new QHBoxLayout(brRow);
    brH->setContentsMargins(0, 4, 0, 2);
    auto* brLbl = new QLabel(QStringLiteral("Bitrate"), brRow);
    if (m_fonts)
        m_fonts->reg(brLbl, QStringLiteral("ui_sm"));
    brLbl->setStyleSheet(mutedQss(theme::kTextSec));
    brLbl->setFixedWidth(54);
    m_bitrate = new QSlider(Qt::Horizontal, brRow);
    m_bitrate->setObjectName(QStringLiteral("bitrateSlider"));
    m_bitrate->setAccessibleName(QStringLiteral("Bitrate"));
    m_bitrate->setRange(1, 20);
    m_bitrate->setValue(8);
    m_bitrateValue = new QLabel(QStringLiteral("8 Mbps"), brRow);
    m_bitrateValue->setObjectName(QStringLiteral("bitrateValue"));
    if (m_fonts)
        m_fonts->reg(m_bitrateValue, QStringLiteral("ui_sm"));
    m_bitrateValue->setFixedWidth(58);
    m_bitrateValue->setAlignment(Qt::AlignRight | Qt::AlignVCenter);
    connect(m_bitrate, &QSlider::valueChanged, this, [this](int value) {
        m_bitrateValue->setText(QStringLiteral("%1 Mbps").arg(value));
        emitOptionsChanged();
    });
    brH->addWidget(brLbl);
    brH->addWidget(m_bitrate, 1);
    brH->addWidget(m_bitrateValue);
    col->addWidget(brRow);

    // Max size dropdown (_MAX_SIZE_MAP)
    m_maxSize = new QComboBox(content);
    m_maxSize->setObjectName(QStringLiteral("maxSizeCombo"));
    m_maxSize->setAccessibleName(QStringLiteral("Max size"));
    m_maxSize->addItem(QStringLiteral("No limit"), 0);
    for (int size : {480, 720, 1080, 1440, 2160})
        m_maxSize->addItem(QStringLiteral("%1p").arg(size), size);
    addFieldRow(col, QStringLiteral("Max size"), m_maxSize);

    m_codec = new QComboBox(content);
    m_codec->setObjectName(QStringLiteral("codecCombo"));
    m_codec->setAccessibleName(QStringLiteral("Codec"));
    m_codec->addItem(QStringLiteral("H.264"), int(SessionOptions::Codec::H264));
    m_codec->addItem(QStringLiteral("H.265"), int(SessionOptions::Codec::H265));
    m_codec->addItem(QStringLiteral("AV1"), int(SessionOptions::Codec::AV1));
    addFieldRow(col, QStringLiteral("Codec"), m_codec);

    // WINDOW & INPUT
    div();
    sec(QStringLiteral("WINDOW & INPUT"));
    m_fullscreen = addCheck(col, QStringLiteral("fullscreen"), QStringLiteral("Fullscreen"));
    m_alwaysOnTop = addCheck(col, QStringLiteral("alwaysOnTop"), QStringLiteral("Always on Top"));
    m_borderless = addCheck(col, QStringLiteral("borderless"), QStringLiteral("Borderless Window"));
    for (QCheckBox* cb : {m_fullscreen, m_alwaysOnTop, m_borderless})
        cb->setToolTip(QStringLiteral("External scrcpy window only"));
    m_viewOnly = addCheck(col, QStringLiteral("viewOnly"), QStringLiteral("View Only (no control)"));
    m_uhidKeyboard = addCheck(col, QStringLiteral("uhidKeyboard"), QStringLiteral("Physical Keyboard (UHID)"));
    m_uhidKeyboard->setToolTip(QStringLiteral("External scrcpy window only (not implemented in in-app tabs yet)"));

    m_maxFps = new QLineEdit(content);
    m_maxFps->setObjectName(QStringLiteral("maxFpsEdit"));
    m_maxFps->setAccessibleName(QStringLiteral("Max FPS"));
    m_maxFps->setPlaceholderText(QStringLiteral("e.g. 60"));
    m_maxFps->setValidator(new QRegularExpressionValidator(QRegularExpression(QStringLiteral(R"(\d{0,4})")), m_maxFps));
    m_maxFps->setMinimumHeight(28);
    addFieldRow(col, QStringLiteral("Max FPS"), m_maxFps);

    m_orientation = new QComboBox(content);
    m_orientation->setObjectName(QStringLiteral("orientationCombo"));
    m_orientation->setAccessibleName(QStringLiteral("Rotate"));
    m_orientation->addItem(QStringLiteral("Default"), -1);
    for (int deg : {0, 90, 180, 270})
        m_orientation->addItem(QString::number(deg), deg);
    addFieldRow(col, QStringLiteral("Rotate"), m_orientation);

    m_crop = new QLineEdit(content);
    m_crop->setObjectName(QStringLiteral("cropEdit"));
    m_crop->setAccessibleName(QStringLiteral("Crop"));
    m_crop->setPlaceholderText(QStringLiteral("W:H:X:Y"));
    // Digits and colons only (partial input is fine): the value reaches `adb shell` (PROTO §A.2).
    m_crop->setValidator(new QRegularExpressionValidator(
        QRegularExpression(QStringLiteral(R"(\d{1,5}:\d{1,5}:\d{1,5}:\d{1,5})")), m_crop));
    m_crop->setMinimumHeight(28);
    addFieldRow(col, QStringLiteral("Crop"), m_crop);

    // CAPTURE & RELIABILITY
    div();
    sec(QStringLiteral("CAPTURE & RELIABILITY"));
    m_recordEnabled = addCheck(col, QStringLiteral("recordEnabled"), QStringLiteral("Record session to file…"));
    m_autoReconnect = addCheck(col, QStringLiteral("autoReconnect"), QStringLiteral("Auto-reconnect on drop"));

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
    col->addStretch(1);

    // Every option control reports through optionsChanged().
    for (QComboBox* combo : {m_maxSize, m_codec, m_orientation})
        connect(combo, &QComboBox::currentIndexChanged, this, &Sidebar::emitOptionsChanged);
    for (QLineEdit* edit : {m_maxFps, m_crop})
        connect(edit, &QLineEdit::textChanged, this, &Sidebar::emitOptionsChanged);
}

QCheckBox* Sidebar::addCheck(QVBoxLayout* col, const QString& objectName, const QString& text)
{
    auto* cb = new QCheckBox(text, col->parentWidget());
    cb->setObjectName(objectName);
    clipWidth(cb);
    if (m_fonts)
        m_fonts->reg(cb, QStringLiteral("ui_sm"));
    connect(cb, &QCheckBox::toggled, this, &Sidebar::emitOptionsChanged);
    col->addWidget(cb);
    return cb;
}

void Sidebar::addFieldRow(QVBoxLayout* col, const QString& label, QWidget* field)
{
    // _field_row: "Label  [ widget ]".
    auto* row = new QWidget(col->parentWidget());
    auto* h = new QHBoxLayout(row);
    h->setContentsMargins(0, 4, 0, 2);
    auto* lbl = new QLabel(label, row);
    if (m_fonts) {
        m_fonts->reg(lbl, QStringLiteral("ui_sm"));
        m_fonts->reg(field, QStringLiteral("ui_sm"));
    }
    lbl->setStyleSheet(mutedQss(theme::kTextSec));
    lbl->setFixedWidth(54);
    h->addWidget(lbl);
    h->addWidget(field, 1);
    col->addWidget(row);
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
    m_devices = devices;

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
    const QString ip = m_ip->text().trimmed();
    if (ip.isEmpty())
        return {};
    if (ip.contains(QLatin1Char(':')))   // a whole "ip:port" typed into the IP entry
        return ip;
    const QString port = m_port->text().trimmed();
    return ip + QLatin1Char(':') + (port.isEmpty() ? QString::fromLatin1(kDefaultPort) : port);
}

SessionOptions Sidebar::options() const
{
    SessionOptions o = m_base;
    o.codec = static_cast<SessionOptions::Codec>(m_codec->currentData().toInt());
    o.bitrateMbps = m_bitrate->value();
    o.maxSize = m_maxSize->currentData().toInt();
    o.stayAwake = m_stayAwake->isChecked();
    o.showTouches = m_showTouches->isChecked();
    o.turnScreenOff = m_turnScreenOff->isChecked();
    o.clipboardAutosync = m_clipboardAutosync->isChecked();
    o.powerOffOnClose = m_powerOffOnClose->isChecked();
    o.fullscreen = m_fullscreen->isChecked();
    o.alwaysOnTop = m_alwaysOnTop->isChecked();
    o.borderless = m_borderless->isChecked();
    o.viewOnly = m_viewOnly->isChecked();
    o.keyboard = m_uhidKeyboard->isChecked() ? SessionOptions::Keyboard::Uhid : SessionOptions::Keyboard::Sdk;
    bool ok = false;
    const int fps = m_maxFps->text().trimmed().toInt(&ok);
    o.maxFps = ok && fps > 0 ? fps : 0;
    o.orientation = m_orientation->currentData().toInt();
    o.crop = m_crop->text().trimmed();
    o.recordEnabled = m_recordEnabled->isChecked();
    o.autoReconnect = m_autoReconnect->isChecked();
    return o;
}

void Sidebar::setOptions(const SessionOptions& o)
{
    m_updating = true;
    m_base = o;
    m_codec->setCurrentIndex(std::max(0, m_codec->findData(int(o.codec))));
    m_bitrate->setValue(o.bitrateMbps);
    while (m_maxSize->count() > kStandardMaxSizes)
        m_maxSize->removeItem(kStandardMaxSizes);
    int sizeIndex = m_maxSize->findData(o.maxSize);
    if (sizeIndex < 0) {   // not one of the choices: keep it as an extra entry
        m_maxSize->addItem(QStringLiteral("%1p").arg(o.maxSize), o.maxSize);
        sizeIndex = m_maxSize->count() - 1;
    }
    m_maxSize->setCurrentIndex(sizeIndex);
    m_stayAwake->setChecked(o.stayAwake);
    m_showTouches->setChecked(o.showTouches);
    m_turnScreenOff->setChecked(o.turnScreenOff);
    m_clipboardAutosync->setChecked(o.clipboardAutosync);
    m_powerOffOnClose->setChecked(o.powerOffOnClose);
    m_fullscreen->setChecked(o.fullscreen);
    m_alwaysOnTop->setChecked(o.alwaysOnTop);
    m_borderless->setChecked(o.borderless);
    m_viewOnly->setChecked(o.viewOnly);
    m_uhidKeyboard->setChecked(o.keyboard == SessionOptions::Keyboard::Uhid);
    m_maxFps->setText(o.maxFps > 0 ? QString::number(o.maxFps) : QString());
    m_orientation->setCurrentIndex(std::max(0, m_orientation->findData(o.orientation)));
    m_crop->setText(o.crop);
    m_recordEnabled->setChecked(o.recordEnabled);
    m_autoReconnect->setChecked(o.autoReconnect);
    m_updating = false;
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

bool Sidebar::externalMode() const
{
    return m_externalMode->isChecked();
}

QMenu* Sidebar::createDeviceMenu(const QString& id, QWidget* parent)
{
    const SidebarDevice* d = device(id);
    const bool wireless = d && isEndpoint(d->serialOrEndpoint);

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
    add(QStringLiteral("Switch USB → Wi-Fi (adb tcpip)"), "tcpip", d && !wireless);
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
    m_connect->setEnabled(!m_selectedId.isEmpty() || !m_ip->text().trimmed().isEmpty());
    m_screenshot->setEnabled(!m_selectedId.isEmpty());
}

void Sidebar::emitOptionsChanged()
{
    if (!m_updating)
        emit optionsChanged(options());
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
