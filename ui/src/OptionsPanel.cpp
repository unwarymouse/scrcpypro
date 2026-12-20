#include "sp/ui/OptionsPanel.h"

#include "sp/ui/Fonts.h"
#include "sp/ui/Theme.h"

#include <QCheckBox>
#include <QComboBox>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QRegularExpression>
#include <QRegularExpressionValidator>
#include <QSlider>
#include <QVBoxLayout>

#include <algorithm>

namespace sp::ui {

namespace {

constexpr int kStandardMaxSizes = 6;   // "No limit" .. "2160p"; a custom size is appended after them

// The sidebar column is a fixed 300 px: a check box whose label is wider is clipped at the edge
// instead of widening the scroll area's content past the viewport (which hid the port entry, the
// bitrate value and the row badges).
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

OptionsPanel::OptionsPanel(Fonts* fonts, QWidget* parent)
    : QWidget(parent)
    , m_fonts(fonts)
{
    build();
    setOptions(SessionOptions{});
}

void OptionsPanel::build()
{
    m_col = new QVBoxLayout(this);
    m_col->setContentsMargins(0, 0, 0, 0);
    m_col->setSpacing(2);

    auto sec = [this](const QString& text) {
        auto* lbl = new QLabel(text, this);
        if (m_fonts)
            m_fonts->reg(lbl, QStringLiteral("label"));
        lbl->setStyleSheet(mutedQss(theme::kMuted));
        m_col->addSpacing(8);
        m_col->addWidget(lbl);
    };
    auto div = [this] {
        auto* d = new QFrame(this);
        d->setObjectName(QStringLiteral("divider"));
        d->setFixedHeight(1);
        m_col->addSpacing(6);
        m_col->addWidget(d);
    };

    // SCRCPY OPTIONS
    sec(QStringLiteral("SCRCPY OPTIONS"));
    m_scrcpyTopIndex = m_col->count();
    m_stayAwake = addCheck(QStringLiteral("stayAwake"), QStringLiteral("Stay Awake"));
    m_showTouches = addCheck(QStringLiteral("showTouches"), QStringLiteral("Show Touches"));
    m_turnScreenOff = addCheck(QStringLiteral("turnScreenOff"), QStringLiteral("Turn Screen Off"));
    m_clipboardAutosync = addCheck(QStringLiteral("clipboardAutosync"), QStringLiteral("Clipboard Sync"));
    m_powerOffOnClose = addCheck(QStringLiteral("powerOffOnClose"), QStringLiteral("Power Off Device on Close"));
    m_scrcpyExtraIndex = m_col->count();

    // Bitrate slider
    auto* brRow = new QWidget(this);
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
    m_col->addWidget(brRow);

    // Max size dropdown (_MAX_SIZE_MAP)
    m_maxSize = new QComboBox(this);
    m_maxSize->setObjectName(QStringLiteral("maxSizeCombo"));
    m_maxSize->setAccessibleName(QStringLiteral("Max size"));
    m_maxSize->addItem(QStringLiteral("No limit"), 0);
    for (int size : {480, 720, 1080, 1440, 2160})
        m_maxSize->addItem(QStringLiteral("%1p").arg(size), size);
    addFieldRow(QStringLiteral("Max size"), m_maxSize);

    m_codec = new QComboBox(this);
    m_codec->setObjectName(QStringLiteral("codecCombo"));
    m_codec->setAccessibleName(QStringLiteral("Codec"));
    m_codec->addItem(QStringLiteral("H.264"), int(SessionOptions::Codec::H264));
    m_codec->addItem(QStringLiteral("H.265"), int(SessionOptions::Codec::H265));
    m_codec->addItem(QStringLiteral("AV1"), int(SessionOptions::Codec::AV1));
    addFieldRow(QStringLiteral("Codec"), m_codec);

    // WINDOW & INPUT
    div();
    sec(QStringLiteral("WINDOW & INPUT"));
    m_fullscreen = addCheck(QStringLiteral("fullscreen"), QStringLiteral("Fullscreen"));
    m_alwaysOnTop = addCheck(QStringLiteral("alwaysOnTop"), QStringLiteral("Always on Top"));
    m_borderless = addCheck(QStringLiteral("borderless"), QStringLiteral("Borderless Window"));
    for (QCheckBox* cb : {m_fullscreen, m_alwaysOnTop, m_borderless})
        cb->setToolTip(QStringLiteral("External scrcpy window only"));
    m_viewOnly = addCheck(QStringLiteral("viewOnly"), QStringLiteral("View Only (no control)"));
    m_hwDecode = addCheck(QStringLiteral("hwDecode"), QStringLiteral("Hardware Decoding"));
    m_hwDecode->setToolTip(QStringLiteral("In-app tabs: decode the video on the graphics card when it can (less CPU load at "
                                          "high resolutions); otherwise the tab decodes in software as usual."));
    m_audio = addCheck(QStringLiteral("audio"), QStringLiteral("Forward Audio"));
    m_audio->setToolTip(QStringLiteral("Play the device's sound on this PC (Android 11 or newer). The device itself goes "
                                       "silent while it is mirrored. A tab has a Mute button."));
    m_uhidKeyboard = addCheck(QStringLiteral("uhidKeyboard"), QStringLiteral("Physical Keyboard (UHID)"));
    m_uhidKeyboard->setToolTip(QStringLiteral("Type through a simulated USB keyboard: every key and shortcut reaches the device, "
                                              "which applies its own layout (set it on the device under Settings → "
                                              "System → Keyboard → Physical keyboard). Off: keys are injected as "
                                              "Android key events and text."));

    m_maxFps = new QLineEdit(this);
    m_maxFps->setObjectName(QStringLiteral("maxFpsEdit"));
    m_maxFps->setAccessibleName(QStringLiteral("Max FPS"));
    m_maxFps->setPlaceholderText(QStringLiteral("e.g. 60"));
    m_maxFps->setValidator(new QRegularExpressionValidator(QRegularExpression(QStringLiteral(R"(\d{0,4})")), m_maxFps));
    m_maxFps->setMinimumHeight(28);
    addFieldRow(QStringLiteral("Max FPS"), m_maxFps);

    m_orientation = new QComboBox(this);
    m_orientation->setObjectName(QStringLiteral("orientationCombo"));
    m_orientation->setAccessibleName(QStringLiteral("Rotate"));
    m_orientation->addItem(QStringLiteral("Default"), -1);
    for (int deg : {0, 90, 180, 270})
        m_orientation->addItem(QString::number(deg), deg);
    addFieldRow(QStringLiteral("Rotate"), m_orientation);

    m_crop = new QLineEdit(this);
    m_crop->setObjectName(QStringLiteral("cropEdit"));
    m_crop->setAccessibleName(QStringLiteral("Crop"));
    m_crop->setPlaceholderText(QStringLiteral("W:H:X:Y"));
    // Digits and colons only (partial input is fine): the value reaches `adb shell` (PROTO §A.2).
    m_crop->setValidator(new QRegularExpressionValidator(
        QRegularExpression(QStringLiteral(R"(\d{1,5}:\d{1,5}:\d{1,5}:\d{1,5})")), m_crop));
    m_crop->setMinimumHeight(28);
    addFieldRow(QStringLiteral("Crop"), m_crop);

    // CAPTURE & RELIABILITY
    div();
    sec(QStringLiteral("CAPTURE & RELIABILITY"));
    m_recordEnabled = addCheck(QStringLiteral("recordEnabled"), QStringLiteral("Record session to file…"));
    m_autoReconnect = addCheck(QStringLiteral("autoReconnect"), QStringLiteral("Auto-reconnect on drop"));

    // Every option control reports through optionsChanged().
    for (QComboBox* combo : {m_maxSize, m_codec, m_orientation})
        connect(combo, &QComboBox::currentIndexChanged, this, &OptionsPanel::emitOptionsChanged);
    for (QLineEdit* edit : {m_maxFps, m_crop})
        connect(edit, &QLineEdit::textChanged, this, &OptionsPanel::emitOptionsChanged);
}

QCheckBox* OptionsPanel::addCheck(const QString& objectName, const QString& text)
{
    auto* cb = new QCheckBox(text, this);
    cb->setObjectName(objectName);
    clipWidth(cb);
    if (m_fonts)
        m_fonts->reg(cb, QStringLiteral("ui_sm"));
    connect(cb, &QCheckBox::toggled, this, &OptionsPanel::emitOptionsChanged);
    m_col->addWidget(cb);
    return cb;
}

void OptionsPanel::addFieldRow(const QString& label, QWidget* field)
{
    // _field_row: "Label  [ widget ]".
    auto* row = new QWidget(this);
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
    m_col->addWidget(row);
}

void OptionsPanel::addScrcpyOptionWidget(QWidget* widget)
{
    m_col->insertWidget(m_scrcpyExtraIndex++, widget);
}

void OptionsPanel::addScrcpyTopWidget(QWidget* widget)
{
    m_col->insertWidget(m_scrcpyTopIndex++, widget);
    ++m_scrcpyExtraIndex;
}

SessionOptions OptionsPanel::options() const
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
    o.audio = m_audio->isChecked();
    o.hwDecode = m_hwDecode->isChecked();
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

void OptionsPanel::setOptions(const SessionOptions& o)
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
    m_audio->setChecked(o.audio);
    m_hwDecode->setChecked(o.hwDecode);
    m_uhidKeyboard->setChecked(o.keyboard == SessionOptions::Keyboard::Uhid);
    m_maxFps->setText(o.maxFps > 0 ? QString::number(o.maxFps) : QString());
    m_orientation->setCurrentIndex(std::max(0, m_orientation->findData(o.orientation)));
    m_crop->setText(o.crop);
    m_recordEnabled->setChecked(o.recordEnabled);
    m_autoReconnect->setChecked(o.autoReconnect);
    m_updating = false;
}

void OptionsPanel::emitOptionsChanged()
{
    if (!m_updating)
        emit optionsChanged(options());
}

} // namespace sp::ui
