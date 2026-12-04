#include "sp/ui/Fonts.h"

#include "sp/Settings.h"

#include <QApplication>

namespace sp::ui {

namespace {

QFont makeFont(const QString& family, int size, bool bold = false)
{
    QFont f(family, size);
    f.setBold(bold);
    return f;
}

} // namespace

Fonts::Fonts(QObject* parent)
    : QObject(parent)
{
    const Settings defaults{QString()};   // never loaded or saved: only its default values are read
    rebuild(defaults);
}

void Fonts::reg(QWidget* widget, const QString& role)
{
    if (!widget)
        return;
    const QString r = normalized(role);
    widget->setFont(m_fonts.value(r));
    // Prune deleted widgets (device refreshes rebuild rows) and drop any earlier registration of
    // this widget: one widget has one role, and the registry never grows with dead entries.
    for (auto& widgets : m_widgets)
        widgets.removeIf([widget](const QPointer<QWidget>& w) { return w.isNull() || w.data() == widget; });
    m_widgets[r].append(QPointer<QWidget>(widget));
}

void Fonts::apply(const Settings& settings)
{
    rebuild(settings);
    if (qobject_cast<QApplication*>(QCoreApplication::instance()))
        QApplication::setFont(m_fonts.value("ui"));
    for (auto it = m_widgets.begin(); it != m_widgets.end(); ++it) {
        const QFont font = m_fonts.value(it.key());
        auto& widgets = it.value();
        widgets.removeIf([](const QPointer<QWidget>& w) { return w.isNull(); });
        for (const QPointer<QWidget>& w : widgets)
            w->setFont(font);
    }
}

QFont Fonts::font(const QString& role) const
{
    return m_fonts.value(normalized(role));
}

qsizetype Fonts::registeredCount() const
{
    qsizetype n = 0;
    for (const auto& widgets : m_widgets)
        n += widgets.size();
    return n;
}

void Fonts::rebuild(const Settings& settings)
{
    // _ui_role_specs: every UI role shares the base size, only the weight differs.
    const QString& fam = settings.uiFontFamily;
    const int size = settings.uiFontSize;
    m_fonts.insert("title", makeFont(fam, size, true));
    m_fonts.insert("ui", makeFont(fam, size));
    m_fonts.insert("ui_bold", makeFont(fam, size, true));
    m_fonts.insert("ui_sm", makeFont(fam, size));
    m_fonts.insert("label", makeFont(fam, size, true));
    m_fonts.insert("label_sm", makeFont(fam, size));
    m_fonts.insert("status", makeFont(fam, size));
    m_fonts.insert("log", makeFont(settings.logFontFamily, settings.logFontSize));
}

QString Fonts::normalized(const QString& role) const
{
    return m_fonts.contains(role) ? role : QStringLiteral("ui");
}

} // namespace sp::ui
