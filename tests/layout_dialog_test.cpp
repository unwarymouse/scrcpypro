#include "sp/ui/Fonts.h"
#include "sp/ui/LayoutDialog.h"
#include "sp/ui/Theme.h"

#include <QApplication>
#include <QComboBox>
#include <QLabel>
#include <QPushButton>
#include <QRadioButton>
#include <QRegularExpression>
#include <QSignalSpy>
#include <QStandardItemModel>
#include <QtTest>

using sp::ui::Fonts;
using sp::ui::LayoutDialog;
using Device = LayoutDialog::Device;

namespace {

const Device kA{QStringLiteral("a"), QStringLiteral("T807D"), QStringLiteral("192.168.1.51:5555"), false, false};
const Device kB{QStringLiteral("b"), QStringLiteral("Pixel 8 Pro"), QStringLiteral("192.168.1.190:5555"), true, false};
const Device kC{QStringLiteral("c"), QStringLiteral("Pixel 7"), QStringLiteral("192.168.1.191:5555"), true, false};
const Device kExternal{QStringLiteral("x"), QStringLiteral("Tablet"), QStringLiteral("R52"), true, true};

template <typename T>
T* child(QWidget& w, const char* name)
{
    return w.findChild<T*>(QLatin1String(name));
}

// What a user's pick from the open list does.
void choose(QComboBox* combo, const QString& id)
{
    const int index = combo->findData(id);
    combo->setCurrentIndex(index);
    emit combo->activated(index);
}

} // namespace

class LayoutDialogTest : public QObject {
    Q_OBJECT

private slots:
    void initTestCase() { qApp->setStyleSheet(sp::ui::theme::stylesheet()); }
    void init() { QTest::failOnWarning(QRegularExpression(QStringLiteral(".*"))); }

    void starts_with_live_phones_in_single_pane()
    {
        Fonts fonts;
        LayoutDialog d({kA, kB, kC}, false, {}, {}, &fonts);
        QVERIFY(!d.dualPane());
        QVERIFY(child<QRadioButton>(d, "singlePane")->isChecked());
        QCOMPARE(d.leftId(), QStringLiteral("b"));   // live ones before the one that is not
        QCOMPARE(d.rightId(), QStringLiteral("c"));
        auto* left = child<QComboBox>(d, "leftCombo");
        QCOMPARE(left->count(), 3);
        QCOMPARE(left->currentText(), QStringLiteral("Pixel 8 Pro · 192.168.1.190:5555 (live)"));
        QVERIFY(!left->isEnabled());   // only dual pane has phones to pick

        child<QRadioButton>(d, "dualPane")->click();
        QVERIFY(d.dualPane());
        QVERIFY(left->isEnabled());
        QVERIFY(child<QComboBox>(d, "rightCombo")->isEnabled());

        QSignalSpy accepted(&d, &QDialog::accepted);
        child<QPushButton>(d, "primary")->click();
        QCOMPARE(accepted.count(), 1);
    }

    void remembered_phones_keep_their_sides()
    {
        LayoutDialog d({kA, kB, kC}, true, QStringLiteral("c"), QStringLiteral("a"), nullptr);
        QVERIFY(d.dualPane());
        QCOMPARE(d.leftId(), QStringLiteral("c"));
        QCOMPARE(d.rightId(), QStringLiteral("a"));

        // One of them offline (not listed): the other keeps its side, the gap is filled.
        LayoutDialog gap({kA, kB}, true, QStringLiteral("gone"), QStringLiteral("b"), nullptr);
        QCOMPARE(gap.leftId(), QStringLiteral("a"));
        QCOMPARE(gap.rightId(), QStringLiteral("b"));
    }

    void same_phone_twice_swaps()
    {
        LayoutDialog d({kA, kB, kC}, true, QStringLiteral("a"), QStringLiteral("b"), nullptr);
        auto* left = child<QComboBox>(d, "leftCombo");
        auto* right = child<QComboBox>(d, "rightCombo");
        choose(left, QStringLiteral("b"));
        QCOMPARE(d.leftId(), QStringLiteral("b"));
        QCOMPARE(d.rightId(), QStringLiteral("a"));
        QCOMPARE(right->currentData().toString(), QStringLiteral("a"));
        choose(right, QStringLiteral("c"));
        QCOMPARE(d.leftId(), QStringLiteral("b"));
        QCOMPARE(d.rightId(), QStringLiteral("c"));
        child<QPushButton>(d, "swapButton")->click();
        QCOMPARE(d.leftId(), QStringLiteral("c"));
        QCOMPARE(d.rightId(), QStringLiteral("b"));
        QCOMPARE(left->currentData().toString(), QStringLiteral("c"));
    }

    void external_windows_do_not_count()
    {
        LayoutDialog d({kExternal, kA, kB}, true, QStringLiteral("x"), QStringLiteral("a"), nullptr);
        QCOMPARE(d.leftId(), QStringLiteral("b"));
        QCOMPARE(d.rightId(), QStringLiteral("a"));
        auto* model = qobject_cast<QStandardItemModel*>(child<QComboBox>(d, "leftCombo")->model());
        QVERIFY(model);
        QVERIFY(!model->item(0)->isEnabled());
        QVERIFY(model->item(1)->isEnabled());

        LayoutDialog few({kExternal, kA}, true, QStringLiteral("a"), QStringLiteral("x"), nullptr);
        QVERIFY(!few.dualPane());
        QVERIFY(!child<QRadioButton>(few, "dualPane")->isEnabled());
        QCOMPARE(child<QLabel>(few, "layoutHint")->text(), QStringLiteral("Connect a second phone to use dual pane."));
        LayoutDialog none({}, false, {}, {}, nullptr);
        QVERIFY(!none.dualPane());
    }
};

QTEST_MAIN(LayoutDialogTest)
#include "layout_dialog_test.moc"
