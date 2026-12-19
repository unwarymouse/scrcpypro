#include "sp/DeviceStore.h"
#include "sp/Settings.h"
#include "sp/adb/AdbClient.h"
#include "sp/ui/AppController.h"
#include "sp/ui/MainWindow.h"
#include "sp/ui/PairDialog.h"
#include "sp/ui/Sidebar.h"
#include "sp/ui/Theme.h"

#include <QApplication>
#include <QFile>
#include <QKeyEvent>
#include <QLabel>
#include <QLineEdit>
#include <QPointer>
#include <QPushButton>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTimer>
#include <QtTest>

#include <memory>

using sp::ui::AppController;
using sp::ui::PairDialog;
using sp::ui::Sidebar;

namespace {

const QString kFakeAdb = QStringLiteral(TESTS_DIR "/fake_adb.py");
const QString kPairing = QStringLiteral("192.168.1.50:37123");
const QString kEndpoint = QStringLiteral("192.168.1.50:5555");

// The offscreen QPA leaves some QPlatformWindow hooks at their defaults ("This plugin does not
// support raise()" and similar). That is the test platform talking, not the code under test.
QtMessageHandler g_prevHandler = nullptr;

void filteringHandler(QtMsgType type, const QMessageLogContext& ctx, const QString& msg)
{
    if (QGuiApplication::platformName() == QLatin1String("offscreen")
        && msg.startsWith(QLatin1String("This plugin does not support ")))
        return;
    if (g_prevHandler)
        g_prevHandler(type, ctx, msg);
}

template <typename T>
T* child(const QObject& parent, const char* name)
{
    T* w = parent.findChild<T*>(QLatin1String(name));
    if (!w)
        qWarning("missing child %s", name);
    return w;
}

QLineEdit* addressEdit(const PairDialog& d) { return child<QLineEdit>(d, "pairAddressEdit"); }
QLineEdit* codeEdit(const PairDialog& d) { return child<QLineEdit>(d, "pairCodeEdit"); }
QLineEdit* portEdit(const PairDialog& d) { return child<QLineEdit>(d, "connectPortEdit"); }
QPushButton* pairButton(const PairDialog& d) { return child<QPushButton>(d, "primary"); }
QPushButton* closeButton(const PairDialog& d) { return child<QPushButton>(d, "ghost"); }
QLabel* statusLabel(const PairDialog& d) { return child<QLabel>(d, "statusLabel"); }

QStringList fileLines(const QString& path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly))
        return {};
    return QString::fromUtf8(f.readAll()).split(QLatin1Char('\n'), Qt::SkipEmptyParts);
}

void fill(PairDialog& d, const QString& address, const QString& code, const QString& port = QString())
{
    addressEdit(d)->setText(address);
    codeEdit(d)->setText(code);
    if (!port.isNull())
        portEdit(d)->setText(port);
}

void pressEscape(QWidget* w)
{
    QKeyEvent esc(QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier);
    QApplication::sendEvent(w, &esc);
}

QPushButton* buttonWithText(const QWidget& parent, const QString& text)
{
    for (QPushButton* b : parent.findChildren<QPushButton*>()) {
        if (b->text() == text)
            return b;
    }
    return nullptr;
}

} // namespace

class PairDialogTest : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase()
    {
        g_prevHandler = qInstallMessageHandler(&filteringHandler);
        qApp->setStyleSheet(sp::ui::theme::stylesheet());
    }
    void cleanupTestCase() { qInstallMessageHandler(g_prevHandler); }
    void init()
    {
        QTest::failOnWarning(QRegularExpression(QStringLiteral(".*")));
        sp::Settings::setLegacyPathForTests(QString());   // never the real launcher's file
        QVERIFY(m_dir.isValid());
        m_adbLog = m_dir.filePath(QStringLiteral("adb.log"));
        QFile::remove(m_adbLog);
        qputenv("FAKE_ADB_LOG", m_adbLog.toLocal8Bit());
    }
    void cleanup()
    {
        qunsetenv("FAKE_ADB_LOG");
        qunsetenv("FAKE_ADB_SCENARIO");
    }

    void pair_then_connect_happy_path()
    {
        sp::AdbClient adb{QStringLiteral(TESTS_PYTHON), {kFakeAdb}};
        PairDialog d(&adb);
        d.show();
        QCOMPARE(portEdit(d)->text(), QStringLiteral("5555"));
        QSignalSpy paired(&d, &PairDialog::paired);
        QStringList logged;
        connect(&d, &PairDialog::log, this, [&](const QString& line) { logged << line; });

        fill(d, kPairing, QStringLiteral("123456"));
        QVERIFY(pairButton(d)->isEnabled());
        pairButton(d)->click();

        // Busy: Pair and Cancel are off, and neither Esc nor closing gets rid of the dialog.
        QCOMPARE(statusLabel(d)->text(), QStringLiteral("Pairing…"));
        QVERIFY(!pairButton(d)->isEnabled());
        QVERIFY(!closeButton(d)->isEnabled());
        pressEscape(&d);
        QVERIFY(!d.close());
        QVERIFY(d.isVisible());

        QVERIFY(paired.wait(15000));
        QCOMPARE(paired.size(), 1);
        QCOMPARE(paired.at(0).at(0).toString(), kEndpoint);
        QCOMPARE(d.pairedEndpoint(), kEndpoint);
        QCOMPARE(statusLabel(d)->text(), QStringLiteral("Connected"));
        QCOMPARE(closeButton(d)->text(), QStringLiteral("Close"));
        QVERIFY(closeButton(d)->isEnabled());
        QVERIFY(!pairButton(d)->isEnabled());

        const QStringList calls = fileLines(m_adbLog);
        QCOMPARE(calls, (QStringList{QStringLiteral("pair 192.168.1.50:37123 123456"),
                                     QStringLiteral("connect 192.168.1.50:5555")}));
        QCOMPARE(logged.size(), 2);
        QCOMPARE(logged.at(0), QStringLiteral("$ adb pair 192.168.1.50:37123 ******"));   // the fake log has the real code
        QCOMPARE(logged.at(1), QStringLiteral("$ adb connect 192.168.1.50:5555"));

        closeButton(d)->click();
        QVERIFY(!d.isVisible());
    }

    void wrong_code_shows_error_and_stays_open()
    {
        sp::AdbClient adb{QStringLiteral(TESTS_PYTHON), {kFakeAdb}};
        PairDialog d(&adb);
        d.show();
        QSignalSpy paired(&d, &PairDialog::paired);

        fill(d, kPairing, QStringLiteral("000000"));
        pairButton(d)->click();
        QTRY_VERIFY_WITH_TIMEOUT(pairButton(d)->isEnabled(), 15000);

        QVERIFY(d.isVisible());
        QCOMPARE(paired.size(), 0);
        QVERIFY(d.pairedEndpoint().isEmpty());
        QVERIFY2(statusLabel(d)->text().contains(QStringLiteral("Wrong password")), qPrintable(statusLabel(d)->text()));
        QVERIFY(statusLabel(d)->styleSheet().contains(QLatin1String(sp::ui::theme::kWarn)));
        QCOMPARE(statusLabel(d)->textFormat(), Qt::PlainText);   // adb output never renders as rich text
        QCOMPARE(pairButton(d)->text(), QStringLiteral("Pair"));
        QVERIFY(closeButton(d)->isEnabled());
        QCOMPARE(fileLines(m_adbLog), QStringList{QStringLiteral("pair 192.168.1.50:37123 000000")});   // no connect

        // Cancel works again once nothing runs.
        pressEscape(&d);
        QVERIFY(!d.isVisible());
    }

    void connect_failure_keeps_pairing_and_retries_connect()
    {
        qputenv("FAKE_ADB_SCENARIO", "connectfail");
        sp::AdbClient adb{QStringLiteral(TESTS_PYTHON), {kFakeAdb}};
        PairDialog d(&adb);
        d.show();
        QSignalSpy paired(&d, &PairDialog::paired);

        fill(d, kPairing, QStringLiteral("123456"), QStringLiteral("41234"));
        pairButton(d)->click();
        QTRY_VERIFY_WITH_TIMEOUT(pairButton(d)->isEnabled(), 15000);

        QCOMPARE(paired.size(), 0);
        const QString status = statusLabel(d)->text();
        QVERIFY2(status.contains(QStringLiteral("failed to connect")), qPrintable(status));
        QVERIFY2(status.contains(QStringLiteral("Wireless debugging")), qPrintable(status));
        QVERIFY(statusLabel(d)->styleSheet().contains(QLatin1String(sp::ui::theme::kWarn)));
        // Paired already (a code works once): the button now only retries the connect.
        QCOMPARE(pairButton(d)->text(), QStringLiteral("Connect"));
        QVERIFY(!addressEdit(d)->isEnabled());
        QVERIFY(!codeEdit(d)->isEnabled());
        QVERIFY(portEdit(d)->isEnabled());

        qputenv("FAKE_ADB_SCENARIO", "basic");
        portEdit(d)->setText(QStringLiteral("41235"));
        pairButton(d)->click();
        QVERIFY(paired.wait(15000));
        QCOMPARE(paired.at(0).at(0).toString(), QStringLiteral("192.168.1.50:41235"));
        QCOMPARE(fileLines(m_adbLog), (QStringList{QStringLiteral("pair 192.168.1.50:37123 123456"),
                                                   QStringLiteral("connect 192.168.1.50:41234"),
                                                   QStringLiteral("connect 192.168.1.50:41235")}));
    }

    void invalid_input_disables_pair()
    {
        sp::AdbClient adb{QStringLiteral(TESTS_PYTHON), {kFakeAdb}};
        PairDialog d(&adb);
        QVERIFY(!pairButton(d)->isEnabled());   // empty

        const auto enabledFor = [&](const QString& address, const QString& code, const QString& port) {
            fill(d, address, code, port);
            return pairButton(d)->isEnabled();
        };
        QVERIFY(enabledFor(kPairing, QStringLiteral("123456"), QStringLiteral("5555")));
        QVERIFY(!enabledFor(QStringLiteral("192.168.1:37123"), QStringLiteral("123456"), QStringLiteral("5555")));
        QVERIFY(!enabledFor(QStringLiteral("192.168.1.50"), QStringLiteral("123456"), QStringLiteral("5555")));
        QVERIFY(!enabledFor(QStringLiteral("192.168.1.256:37123"), QStringLiteral("123456"), QStringLiteral("5555")));
        QVERIFY(!enabledFor(QStringLiteral("192.168.1.50:70000"), QStringLiteral("123456"), QStringLiteral("5555")));
        QVERIFY(!enabledFor(kPairing, QStringLiteral("12345"), QStringLiteral("5555")));
        QVERIFY(!enabledFor(kPairing, QStringLiteral("1234567"), QStringLiteral("5555")));
        QVERIFY(!enabledFor(kPairing, QStringLiteral("12345a"), QStringLiteral("5555")));
        QVERIFY(!enabledFor(kPairing, QStringLiteral("123456"), QStringLiteral("0")));
        QVERIFY(!enabledFor(kPairing, QStringLiteral("123456"), QStringLiteral("65536")));
        QVERIFY(!enabledFor(kPairing, QStringLiteral("123456"), QString(QLatin1String(""))));
        QVERIFY(enabledFor(kPairing, QStringLiteral("123456"), QStringLiteral("65535")));

        // Typing goes through the validators: letters never reach the code field.
        codeEdit(d)->clear();
        QTest::keyClicks(codeEdit(d), QStringLiteral("12ab34"));
        QCOMPARE(codeEdit(d)->text(), QStringLiteral("1234"));
        QVERIFY(!pairButton(d)->isEnabled());
        QCOMPARE(fileLines(m_adbLog), QStringList());   // nothing ran
    }

    void sidebar_button_opens_dialog()
    {
        Sidebar s(nullptr);
        QSignalSpy requested(&s, &Sidebar::pairRequested);
        QPushButton* pair = buttonWithText(s, QStringLiteral("Pair new device…"));
        QVERIFY(pair);
        QCOMPARE(pair->objectName(), QStringLiteral("ghost"));
        pair->click();
        QCOMPARE(requested.size(), 1);
    }

    void controller_remembers_paired_device()
    {
        QTemporaryDir config;
        sp::AdbClient adb{QStringLiteral(TESTS_PYTHON), {kFakeAdb}};
        auto controller = std::make_unique<AppController>(config.path());
        controller->setAdbClient(&adb);
        QSignalSpy detected(controller.get(), &AppController::detectFinished);
        controller->startup();
        QVERIFY(detected.wait(10000));

        emit controller->window()->sidebar()->pairRequested();
        auto* d = controller->window()->findChild<PairDialog*>();
        QVERIFY(d);
        QVERIFY(d->isVisible());
        emit controller->window()->sidebar()->pairRequested();   // a second request raises the same one
        QCOMPARE(controller->window()->findChildren<PairDialog*>().size(), 1);

        fill(*d, kPairing, QStringLiteral("123456"));
        pairButton(*d)->click();
        QVERIFY(detected.wait(15000));   // paired -> remembered -> a Detect pass

        QVERIFY(controller->store()->byEndpoint(kEndpoint).has_value());
        sp::DeviceStore reloaded(config.filePath(QStringLiteral("devices.json")));
        QVERIFY(reloaded.load());
        QVERIFY(reloaded.byEndpoint(kEndpoint).has_value());   // saved, not just in memory
        QPointer<PairDialog> guard(d);
        closeButton(*d)->click();
        QTRY_VERIFY(guard.isNull());   // WA_DeleteOnClose
    }

    void pairing_during_detect_runs_detect_again()
    {
        QTemporaryDir config;
        sp::AdbClient adb{QStringLiteral(TESTS_PYTHON), {kFakeAdb}};
        auto controller = std::make_unique<AppController>(config.path());
        controller->setAdbClient(&adb);
        QSignalSpy detected(controller.get(), &AppController::detectFinished);
        controller->startup();
        QVERIFY(detected.wait(10000));

        emit controller->window()->sidebar()->pairRequested();
        auto* d = controller->window()->findChild<PairDialog*>();
        QVERIFY(d);
        QFile::remove(m_adbLog);
        detected.clear();
        controller->detect();   // a pass is running (its endpoint list does not have the new device)
        emit d->paired(kEndpoint);
        QVERIFY(controller->store()->byEndpoint(kEndpoint).has_value());

        QTRY_COMPARE_WITH_TIMEOUT(detected.size(), 2, 20000);   // the running pass, then the re-run
        QVERIFY(!detected.wait(1500));                           // and only one re-run
        // Only the re-run knew the new endpoint.
        QCOMPARE(fileLines(m_adbLog).count(QStringLiteral("connect 192.168.1.50:5555")), 1);
        d->close();
    }

    // The dialog refuses to close while adb runs, and QCoreApplication::quit() gives up when a
    // window refuses: closing the main window mid-pairing left a process with no main window.
    void quit_while_pairing_ends_the_app()
    {
        QTemporaryDir config;
        sp::AdbClient adb{QStringLiteral(TESTS_PYTHON), {kFakeAdb}};
        auto controller = std::make_unique<AppController>(config.path());
        controller->setAdbClient(&adb);
        QSignalSpy detected(controller.get(), &AppController::detectFinished);
        controller->startup();
        QVERIFY(detected.wait(10000));
        connect(controller.get(), &AppController::shutdownFinished, qApp, &QCoreApplication::quit, Qt::QueuedConnection);

        emit controller->window()->sidebar()->pairRequested();
        auto* d = controller->window()->findChild<PairDialog*>();
        QVERIFY(d);
        fill(*d, kPairing, QStringLiteral("123456"));
        pairButton(*d)->click();
        QVERIFY(d->isBusy());

        QTimer::singleShot(0, controller->window(), &QWidget::close);
        QTimer guard;   // the app did not end by itself
        guard.setSingleShot(true);
        connect(&guard, &QTimer::timeout, qApp, [] { QCoreApplication::exit(7); });
        guard.start(3000);
        QCOMPARE(qApp->exec(), 0);
    }

private:
    QTemporaryDir m_dir;
    QString m_adbLog;
};

QTEST_MAIN(PairDialogTest)
#include "pair_dialog_test.moc"
