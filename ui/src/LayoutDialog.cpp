#include "sp/ui/LayoutDialog.h"

#include "sp/ui/Fonts.h"
#include "sp/ui/Theme.h"

#include <QComboBox>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QRadioButton>
#include <QStandardItemModel>
#include <QVBoxLayout>

#include <utility>

namespace sp::ui {

namespace {

QString colorQss(const char* color)
{
    return QStringLiteral("color: %1; background: transparent;").arg(QLatin1String(color));
}

QString deviceText(const LayoutDialog::Device& d)
{
    QString text = d.serial.isEmpty() || d.title == d.serial ? d.title : QStringLiteral("%1 · %2").arg(d.title, d.serial);
    if (d.external)
        text += QStringLiteral(" (in an external window)");
    else if (d.live)
        text += QStringLiteral(" (live)");
    return text;
}

} // namespace

LayoutDialog::LayoutDialog(const QList<Device>& devices, bool dualPane, const QString& leftId, const QString& rightId,
                           Fonts* fonts, QWidget* parent)
    : QDialog(parent)
{
    setWindowTitle(QStringLiteral("Layout"));
    setModal(true);
    setMinimumWidth(420);

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);
    QWidget* header = buildHeader();
    root->addWidget(header);
    auto* body = new QWidget(this);
    root->addWidget(body, 1);
    auto* col = new QVBoxLayout(body);
    col->setContentsMargins(20, 14, 20, 16);
    col->setSpacing(8);

    m_single = new QRadioButton(QStringLiteral("Single pane: one phone per tab"), body);
    m_single->setObjectName(QStringLiteral("singlePane"));
    m_dual = new QRadioButton(QStringLiteral("Dual pane: two phones side by side in one tab"), body);
    m_dual->setObjectName(QStringLiteral("dualPane"));
    col->addWidget(m_single);
    col->addWidget(m_dual);

    const auto addCombo = [&](const QString& label, const char* objectName) {
        auto* h = new QHBoxLayout;
        h->setContentsMargins(22, 0, 0, 0);
        auto* l = new QLabel(label, body);
        l->setStyleSheet(colorQss(theme::kTextSec));
        l->setFixedWidth(48);
        auto* combo = new QComboBox(body);
        combo->setObjectName(QLatin1String(objectName));
        combo->setAccessibleName(label);
        h->addWidget(l);
        h->addWidget(combo, 1);
        col->addLayout(h);
        if (fonts) {
            fonts->reg(l, QStringLiteral("ui_sm"));
            fonts->reg(combo, QStringLiteral("ui_sm"));
        }
        for (const Device& d : devices) {
            combo->addItem(deviceText(d), d.id);
            if (d.external) {
                if (auto* model = qobject_cast<QStandardItemModel*>(combo->model()))
                    model->item(combo->count() - 1)->setEnabled(false);
            }
        }
        return combo;
    };
    m_left = addCombo(QStringLiteral("Left"), "leftCombo");
    m_right = addCombo(QStringLiteral("Right"), "rightCombo");

    auto* swapRow = new QHBoxLayout;
    m_swap = new QPushButton(QStringLiteral("⇄  Swap"), body);
    m_swap->setObjectName(QStringLiteral("swapButton"));
    m_swap->setAutoDefault(false);
    swapRow->addStretch(1);
    swapRow->addWidget(m_swap);
    col->addLayout(swapRow);

    auto* hint = new QLabel(body);
    hint->setObjectName(QStringLiteral("layoutHint"));
    hint->setWordWrap(true);
    hint->setStyleSheet(colorQss(theme::kTextSec));
    col->addWidget(hint);
    col->addStretch(1);

    // The remembered phones keep their sides; live phones, then the others, fill the gaps.
    QStringList candidates;
    for (const bool live : {true, false})
        for (const Device& d : devices)
            if (!d.external && d.live == live)
                candidates << d.id;
    const bool enough = candidates.size() >= 2;
    if (enough) {
        if (candidates.contains(leftId))
            m_leftId = leftId;
        if (candidates.contains(rightId) && rightId != m_leftId)
            m_rightId = rightId;
        for (QString* side : {&m_leftId, &m_rightId})
            for (const QString& id : std::as_const(candidates))
                if (side->isEmpty() && id != m_leftId && id != m_rightId)
                    *side = id;
    }
    showPicks();
    hint->setText(enough ? QStringLiteral("A phone that is not mirrored yet connects when you press Apply.")
                         : QStringLiteral("Connect a second phone to use dual pane."));
    m_dual->setEnabled(enough);
    (dualPane && enough ? m_dual : m_single)->setChecked(true);

    const auto enablePicks = [this] {
        const bool on = m_dual->isChecked();
        m_left->setEnabled(on);
        m_right->setEnabled(on);
        m_swap->setEnabled(on);
    };
    enablePicks();
    connect(m_dual, &QRadioButton::toggled, this, enablePicks);
    connect(m_left, &QComboBox::activated, this, [this] { pick(true, m_left->currentData().toString()); });
    connect(m_right, &QComboBox::activated, this, [this] { pick(false, m_right->currentData().toString()); });
    connect(m_swap, &QPushButton::clicked, this, [this] { pick(true, QString(m_rightId)); });

    if (fonts) {
        fonts->reg(header->findChild<QLabel*>(QStringLiteral("dialogTitle")), QStringLiteral("title"));
        fonts->reg(m_single, QStringLiteral("ui_sm"));
        fonts->reg(m_dual, QStringLiteral("ui_sm"));
        fonts->reg(m_swap, QStringLiteral("ui_sm"));
        fonts->reg(hint, QStringLiteral("ui_sm"));
    }
}

QWidget* LayoutDialog::buildHeader()
{
    auto* hdr = new QFrame(this);
    hdr->setObjectName(QStringLiteral("header"));
    hdr->setFixedHeight(46);
    auto* h = new QHBoxLayout(hdr);
    h->setContentsMargins(12, 0, 12, 0);

    auto* title = new QLabel(QStringLiteral("Layout"), hdr);
    title->setObjectName(QStringLiteral("dialogTitle"));
    h->addWidget(title, 1);

    auto* cancel = new QPushButton(QStringLiteral("Cancel"), hdr);
    cancel->setObjectName(QStringLiteral("cancelButton"));
    cancel->setAutoDefault(false);
    connect(cancel, &QPushButton::clicked, this, &QDialog::reject);
    h->addWidget(cancel);

    auto* apply = new QPushButton(QStringLiteral("Apply"), hdr);
    apply->setObjectName(QStringLiteral("primary"));
    apply->setDefault(true);
    connect(apply, &QPushButton::clicked, this, &QDialog::accept);
    h->addWidget(apply);
    return hdr;
}

bool LayoutDialog::dualPane() const
{
    return m_dual->isChecked();
}

void LayoutDialog::pick(bool left, const QString& id)
{
    QString& side = left ? m_leftId : m_rightId;
    QString& other = left ? m_rightId : m_leftId;
    if (id == other)
        other = side;   // the two change places
    side = id;
    showPicks();
}

void LayoutDialog::showPicks()
{
    m_left->setCurrentIndex(m_left->findData(m_leftId));
    m_right->setCurrentIndex(m_right->findData(m_rightId));
}

} // namespace sp::ui
