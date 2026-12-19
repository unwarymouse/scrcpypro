#pragma once

#include <QDialog>
#include <QList>
#include <QString>

class QComboBox;
class QPushButton;
class QRadioButton;

namespace sp::ui {

class Fonts;

// The sidebar's "Layout…": single pane (a tab per phone) or dual pane (two phones side by side in
// one tab) and, for dual pane, which phone goes left and which right. Header with Cancel and Apply.
//
// Starts with the remembered phones, else the live ones, else the first ones listed. Picking the
// phone the other side has swaps the two. A phone in an external scrcpy window is listed but cannot
// be picked; with fewer than two to pick from, dual pane is disabled.
//
// Applies nothing itself: the caller reads the result once the dialog is accepted. `fonts` may be
// null and must otherwise outlive the dialog.
class LayoutDialog : public QDialog {
    Q_OBJECT
public:
    struct Device {
        QString id;
        QString title;
        QString serial;
        bool live = false;       // has a session (a tab, or an external window)
        bool external = false;   // ... in an external window
    };

    LayoutDialog(const QList<Device>& devices, bool dualPane, const QString& leftId, const QString& rightId,
                 Fonts* fonts, QWidget* parent = nullptr);

    bool dualPane() const;
    QString leftId() const { return m_leftId; }     // "" when there are not two phones to pick
    QString rightId() const { return m_rightId; }

private:
    QWidget* buildHeader();
    void pick(bool left, const QString& id);
    void showPicks();

    QRadioButton* m_single = nullptr;
    QRadioButton* m_dual = nullptr;
    QComboBox* m_left = nullptr;
    QComboBox* m_right = nullptr;
    QPushButton* m_swap = nullptr;
    QString m_leftId, m_rightId;
};

} // namespace sp::ui
