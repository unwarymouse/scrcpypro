#include "sp/ui/DeviceRow.h"

#include "sp/ui/Fonts.h"
#include "sp/ui/Theme.h"

#include <QContextMenuEvent>
#include <QHBoxLayout>
#include <QLabel>
#include <QMouseEvent>
#include <QStringList>
#include <QTextDocument>
#include <QVBoxLayout>

namespace sp::ui {

namespace {

QString labelQss(const char* color)
{
    return QStringLiteral("color: %1; background: transparent;").arg(QLatin1String(color));
}

QLabel* makeLabel(const QString& text, const QString& qss, Fonts* fonts, const QString& role, QWidget* parent)
{
    auto* l = new QLabel(text, parent);
    l->setTextFormat(Qt::PlainText);   // titles and subtitles come from the device (model, nickname, serial)
    l->setStyleSheet(qss);
    l->setAttribute(Qt::WA_TransparentForMouseEvents, true);
    l->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);   // clip, never widen the sidebar
    if (fonts)
        fonts->reg(l, role);
    return l;
}

} // namespace

DeviceRow::DeviceRow(const SidebarDevice& device, Fonts* fonts, QWidget* parent)
    : QFrame(parent)
    , m_device(device)
{
    setObjectName(QStringLiteral("devRow"));
    setStyleSheet(rowQss(false));
    setCursor(Qt::PointingHandCursor);
    setAccessibleName(device.title);
    setAccessibleDescription(device.subtitle);
    QStringList tip{device.title};
    if (!device.subtitle.isEmpty())
        tip << device.subtitle;
    tip << (device.online ? QStringLiteral("online") : QStringLiteral("offline"));
    setToolTip(Qt::convertFromPlainText(tip.join(QLatin1Char('\n'))));   // a model or nickname is never markup

    auto* h = new QHBoxLayout(this);
    h->setContentsMargins(8, 6, 8, 6);
    h->setSpacing(6);

    // The dot shows reachability (spec §2); the selection is the row's own fill and border.
    QLabel* dot = makeLabel(QStringLiteral("●"), labelQss(device.online ? theme::kAccent : theme::kMuted), fonts,
                            QStringLiteral("ui_sm"), this);
    dot->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
    h->addWidget(dot, 0, Qt::AlignTop);

    auto* text = new QVBoxLayout;
    text->setContentsMargins(0, 0, 0, 0);
    text->setSpacing(0);
    QLabel* title = makeLabel(device.title, labelQss(device.online ? theme::kTextPri : theme::kTextSec), fonts,
                              QStringLiteral("ui_sm"), this);
    text->addWidget(title);
    if (!device.subtitle.isEmpty())
        text->addWidget(makeLabel(device.subtitle, labelQss(theme::kMuted), fonts, QStringLiteral("label_sm"), this));
    h->addLayout(text, 1);

    if (device.connected) {
        const QString bg = device.sessionColor.isValid() ? device.sessionColor.name() : QString::fromLatin1(theme::kAccent);
        QLabel* badge = makeLabel(QStringLiteral("LIVE"),
                                  QStringLiteral("color: %1; background: %2; border-radius: 4px; padding: 0 4px;")
                                      .arg(theme::contrastColor(bg), bg),
                                  fonts, QStringLiteral("label_sm"), this);
        badge->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
        h->addWidget(badge, 0, Qt::AlignVCenter);
    }
}

void DeviceRow::setSelected(bool selected)
{
    if (m_selected == selected)
        return;
    m_selected = selected;
    setStyleSheet(rowQss(selected));
}

QString DeviceRow::rowQss(bool selected)
{
    const char* bg = selected ? theme::kAccentDim : theme::kBgPanel;
    const char* bd = selected ? theme::kAccent : theme::kBorder;
    return QStringLiteral("QFrame#devRow { background: %1; border: 1px solid %2; border-radius: 5px; }")
        .arg(QLatin1String(bg), QLatin1String(bd));
}

void DeviceRow::mousePressEvent(QMouseEvent* event)
{
    if (event->button() == Qt::LeftButton)
        emit clicked(m_device.id);
    QFrame::mousePressEvent(event);
}

void DeviceRow::contextMenuEvent(QContextMenuEvent* event)
{
    emit menuRequested(m_device.id, event->globalPos());
    event->accept();
}

} // namespace sp::ui
