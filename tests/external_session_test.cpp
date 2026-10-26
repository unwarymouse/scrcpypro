#include "sp/SessionOptions.h"
#include "sp/session/ExternalSession.h"

#include <QElapsedTimer>
#include <QSignalSpy>
#include <QtTest>

namespace {

const QString kFakeScrcpy = QStringLiteral(TESTS_DIR "/fake_scrcpy_bin.py");

QStringList logLines(const QSignalSpy& spy)
{
    QStringList lines;
    for (const QList<QVariant>& args : spy)
        lines << args.at(0).toString();
    return lines;
}

} // namespace

class ExternalSessionTest : public QObject
{
    Q_OBJECT

private slots:
    void cleanup() { qunsetenv("FAKE_SCRCPY_IGNORE_TERM"); }

    void start_logs_and_exits()
    {
        sp::ExternalSession session(QStringLiteral(TESTS_PYTHON), QStringLiteral("192.168.1.190:5555"), sp::SessionOptions{},
                                    false);
        session.setPrefixArgs({kFakeScrcpy});
        QSignalSpy logSpy(&session, &sp::ExternalSession::log);
        QSignalSpy startedSpy(&session, &sp::ExternalSession::started);
        QSignalSpy exitedSpy(&session, &sp::ExternalSession::exited);

        session.start();
        QTRY_COMPARE_WITH_TIMEOUT(startedSpy.count(), 1, 5000);
        QVERIFY(session.isRunning());
        QTRY_VERIFY_WITH_TIMEOUT(logSpy.count() >= 4, 5000);

        const QStringList lines = logLines(logSpy);
        // The command line is shown as `scrcpy <cli args>`, whatever the real program is.
        QVERIFY2(lines.first().startsWith(QStringLiteral("$ scrcpy --tcpip=192.168.1.190:5555 --no-audio")),
                 qPrintable(lines.first()));
        QVERIFY(!lines.first().contains(QStringLiteral("python")));
        QCOMPARE(lines.at(1), QStringLiteral("scrcpy 3.3.4 (fake)"));
        QVERIFY2(lines.at(2).startsWith(QStringLiteral("INFO: args: --tcpip=192.168.1.190:5555 --no-audio")),
                 qPrintable(lines.at(2)));
        QCOMPARE(lines.at(3), QStringLiteral("INFO: Renderer: fake"));
        QCOMPARE(exitedSpy.count(), 0);

        QElapsedTimer clock;
        clock.start();
        session.stop();
        QTRY_COMPARE_WITH_TIMEOUT(exitedSpy.count(), 1, 6000);
        QVERIFY2(clock.elapsed() < 2500, qPrintable(QStringLiteral("graceful stop took %1 ms").arg(clock.elapsed())));
        QCOMPARE(exitedSpy.at(0).at(0).toInt(), 0);
        QCOMPARE(exitedSpy.at(0).at(1).toBool(), false);
        QVERIFY(!session.isRunning());
    }

    void stop_kills_after_grace_period()
    {
        qputenv("FAKE_SCRCPY_IGNORE_TERM", "1");
        sp::ExternalSession session(QStringLiteral(TESTS_PYTHON), QStringLiteral("R5CT1234"), sp::SessionOptions{}, false);
        session.setPrefixArgs({kFakeScrcpy});
        QSignalSpy logSpy(&session, &sp::ExternalSession::log);
        QSignalSpy exitedSpy(&session, &sp::ExternalSession::exited);

        session.start();
        QTRY_VERIFY_WITH_TIMEOUT(logSpy.count() >= 4, 5000);
        QVERIFY(logSpy.at(0).at(0).toString().startsWith(QStringLiteral("$ scrcpy --serial R5CT1234")));

        QElapsedTimer clock;
        clock.start();
        session.stop();
        QTRY_COMPARE_WITH_TIMEOUT(exitedSpy.count(), 1, 8000);
        QVERIFY2(clock.elapsed() >= 2500, qPrintable(QStringLiteral("killed after %1 ms").arg(clock.elapsed())));
        QCOMPARE(exitedSpy.at(0).at(1).toBool(), false);
        QVERIFY(!session.isRunning());
    }

    void adb_path_reaches_the_child_as_env_adb()
    {
        sp::ExternalSession session(QStringLiteral(TESTS_PYTHON), QStringLiteral("R5CT1234"), sp::SessionOptions{}, false);
        session.setPrefixArgs({kFakeScrcpy});
        session.setAdbPath(QStringLiteral("C:/tools/platform-tools/adb.exe"));
        QSignalSpy logSpy(&session, &sp::ExternalSession::log);
        QSignalSpy exitedSpy(&session, &sp::ExternalSession::exited);
        session.start();
        QTRY_VERIFY_WITH_TIMEOUT(logLines(logSpy).contains(QStringLiteral("INFO: ADB=C:/tools/platform-tools/adb.exe")), 5000);
        session.stop();
        QTRY_COMPARE_WITH_TIMEOUT(exitedSpy.count(), 1, 6000);
    }

    void missing_binary()
    {
        sp::ExternalSession session(QStringLiteral("definitely-not-here-scrcpy"), QStringLiteral("192.168.1.190:5555"),
                                    sp::SessionOptions{}, false);
        QSignalSpy startedSpy(&session, &sp::ExternalSession::started);
        QSignalSpy exitedSpy(&session, &sp::ExternalSession::exited);

        session.start();
        QTRY_COMPARE_WITH_TIMEOUT(exitedSpy.count(), 1, 5000);
        QCOMPARE(exitedSpy.at(0).at(1).toBool(), true);
        QCOMPARE(startedSpy.count(), 0);
        QVERIFY(!session.isRunning());
        session.stop(); // harmless when nothing runs
        QTest::qWait(50);
        QCOMPARE(exitedSpy.count(), 1);
    }

    void destroyed_while_running_reaps_child()
    {
        auto* session =
            new sp::ExternalSession(QStringLiteral(TESTS_PYTHON), QStringLiteral("R5CT1234"), sp::SessionOptions{}, false);
        session->setPrefixArgs({kFakeScrcpy});
        QSignalSpy startedSpy(session, &sp::ExternalSession::started);
        session->start();
        QTRY_COMPARE_WITH_TIMEOUT(startedSpy.count(), 1, 5000);
        delete session; // must not warn "Destroyed while process is still running"
    }
};

QTEST_GUILESS_MAIN(ExternalSessionTest)
#include "external_session_test.moc"
