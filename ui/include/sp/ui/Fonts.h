#pragma once

#include <QFont>
#include <QHash>
#include <QList>
#include <QObject>
#include <QPointer>
#include <QString>
#include <QWidget>

namespace sp {
class Settings;
}

namespace sp::ui {

// Font role registry. Roles: title, ui, ui_bold, ui_sm, label, label_sm, status (all at the UI
// size; title, ui_bold and label are bold) and log (the output font). Registered widgets get the
// role's font now and again on every apply(); widgets deleted in between are skipped and pruned on
// the next reg(). Registering a widget again replaces its role. Only apply() sets the app font.
class Fonts : public QObject {
    Q_OBJECT
public:
    explicit Fonts(QObject* parent = nullptr);   // starts from the Settings defaults; app font untouched

    void reg(QWidget* widget, const QString& role);   // unknown roles get the "ui" font
    void apply(const Settings& settings);             // rebuild every role, re-apply, set the app font
    QFont font(const QString& role) const;            // unknown roles -> "ui"
    qsizetype registeredCount() const;                // registrations held (live or not yet pruned)

private:
    void rebuild(const Settings& settings);
    QString normalized(const QString& role) const;

    QHash<QString, QFont> m_fonts;
    QHash<QString, QList<QPointer<QWidget>>> m_widgets;
};

} // namespace sp::ui
