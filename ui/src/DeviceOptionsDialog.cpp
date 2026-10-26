#include "sp/ui/DeviceOptionsDialog.h"

#include "sp/ui/Fonts.h"
#include "sp/ui/OptionsPanel.h"
#include "sp/ui/Theme.h"

#include <QCheckBox>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QVBoxLayout>

#include <utility>

namespace sp::ui {

namespace {

QString colorQss(const char* color)
{
    return QStringLiteral("color: %1; background: transparent;").arg(QLatin1String(color));
}

} // namespace

DeviceOptionsDialog::DeviceOptionsDialog(DeviceRecord record, const SessionOptions& globalDefaults, Fonts* fonts,
                                         QWidget* parent)
    : QDialog(parent)
    , m_record(std::move(record))
{
    setWindowTitle(QStringLiteral("%1 — options").arg(m_record.displayName()));
    setModal(true);
    resize(420, 680);
    setMinimumSize(380, 480);

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);
    QWidget* header = buildHeader();
    root->addWidget(header);

    auto* scroll = new QScrollArea(this);
    scroll->setWidgetResizable(true);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    auto* body = new QWidget;
    scroll->setWidget(body);
    root->addWidget(scroll, 1);

    auto* col = new QVBoxLayout(body);
    col->setContentsMargins(20, 12, 20, 12);
    col->setSpacing(2);

    auto* heading = new QLabel(QStringLiteral("DEVICE"), body);
    heading->setStyleSheet(colorQss(theme::kMuted));
    col->addWidget(heading);

    auto* nameRow = new QWidget(body);
    auto* nameH = new QHBoxLayout(nameRow);
    nameH->setContentsMargins(0, 4, 0, 2);
    auto* nameLabel = new QLabel(QStringLiteral("Nickname"), nameRow);
    nameLabel->setStyleSheet(colorQss(theme::kTextSec));
    nameLabel->setFixedWidth(72);
    m_nickname = new QLineEdit(m_record.nickname, nameRow);
    m_nickname->setObjectName(QStringLiteral("nicknameEdit"));
    m_nickname->setAccessibleName(QStringLiteral("Nickname"));
    // Empty = the model name (DeviceRecord::displayName()).
    m_nickname->setPlaceholderText(m_record.model.isEmpty() ? QStringLiteral("Nickname") : m_record.model);
    m_nickname->setMinimumHeight(30);
    nameH->addWidget(nameLabel);
    nameH->addWidget(m_nickname, 1);
    col->addWidget(nameRow);

    const auto check = [body, col](const char* objectName, const QString& text, bool checked) {
        auto* cb = new QCheckBox(text, body);
        cb->setObjectName(QLatin1String(objectName));
        cb->setChecked(checked);
        col->addWidget(cb);
        return cb;
    };
    m_autoConnect = check("autoConnect", QStringLiteral("Auto-connect on startup"), m_record.autoConnect);
    m_autoConnect->setToolTip(QStringLiteral("Detect runs `adb connect` to its Wi-Fi endpoints"));
    m_autoMirror = check("autoMirror", QStringLiteral("Auto-mirror on startup"), m_record.autoMirror);
    m_autoMirror->setToolTip(QStringLiteral("Open an in-app tab for it once the startup Detect finds it online"));

    auto* div = new QFrame(body);
    div->setObjectName(QStringLiteral("divider"));
    div->setFixedHeight(1);
    col->addSpacing(8);
    col->addWidget(div);
    col->addSpacing(6);

    m_custom = check("customOptions", QStringLiteral("Use custom options for this device"),
                     !m_record.optionsOverride.isEmpty());
    m_custom->setToolTip(QStringLiteral("Off: the device uses the sidebar's options"));

    m_panel = new OptionsPanel(fonts, body);
    m_panel->setObjectName(QStringLiteral("optionsPanel"));
    m_panel->setOptions(SessionOptions::fromJson(m_record.optionsOverride, globalDefaults));
    m_panel->setEnabled(m_custom->isChecked());
    connect(m_custom, &QCheckBox::toggled, m_panel, &QWidget::setEnabled);
    col->addWidget(m_panel);
    col->addStretch(1);

    if (fonts) {
        fonts->reg(header->findChild<QLabel*>(QStringLiteral("dialogTitle")), QStringLiteral("title"));
        fonts->reg(heading, QStringLiteral("label"));
        fonts->reg(nameLabel, QStringLiteral("ui_sm"));
        fonts->reg(m_nickname, QStringLiteral("ui"));
        for (QCheckBox* cb : {m_autoConnect, m_autoMirror, m_custom})
            fonts->reg(cb, QStringLiteral("ui_sm"));
    }
    m_nickname->setFocus();
}

QWidget* DeviceOptionsDialog::buildHeader()
{
    auto* hdr = new QFrame(this);
    hdr->setObjectName(QStringLiteral("header"));
    hdr->setFixedHeight(46);
    auto* h = new QHBoxLayout(hdr);
    h->setContentsMargins(12, 0, 12, 0);

    auto* title = new QLabel(m_record.displayName(), hdr);
    title->setObjectName(QStringLiteral("dialogTitle"));
    title->setTextFormat(Qt::PlainText);   // a nickname or model from the device is never rich text
    h->addWidget(title, 1);

    auto* cancel = new QPushButton(QStringLiteral("Cancel"), hdr);
    cancel->setObjectName(QStringLiteral("cancelButton"));
    cancel->setAutoDefault(false);
    connect(cancel, &QPushButton::clicked, this, &QDialog::reject);
    h->addWidget(cancel);

    auto* ok = new QPushButton(QStringLiteral("OK"), hdr);
    ok->setObjectName(QStringLiteral("primary"));
    ok->setDefault(true);
    connect(ok, &QPushButton::clicked, this, &QDialog::accept);
    h->addWidget(ok);
    return hdr;
}

DeviceRecord DeviceOptionsDialog::result() const
{
    DeviceRecord r = m_record;
    r.nickname = m_nickname->text().trimmed();
    r.autoConnect = m_autoConnect->isChecked();
    r.autoMirror = m_autoMirror->isChecked();
    r.optionsOverride = m_custom->isChecked() ? m_panel->options().toJson() : QJsonObject();
    return r;
}

} // namespace sp::ui
