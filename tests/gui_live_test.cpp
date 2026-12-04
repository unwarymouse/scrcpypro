// Live GUI test: the real AppController + MainWindow mirror a real phone in a native tab on the
// real windowing platform (the "manual run" of Task 17, automated). Skipped unless
// SCRCPY_PRO_DEVICE=<ip:port> is set, and on the offscreen QPA (which has no OpenGL, so the
// VideoView would take its QPainter fallback and the GL path would go untested).
//
// It needs the real platform, so run the exe directly, not through ctest (ctest's ENVIRONMENT
// sets QT_QPA_PLATFORM=offscreen):
//
//   $env:PATH = 'C:\Qt\6.10.3\msvc2022_64\bin;<SP_THIRD_PARTY_DIR>\ffmpeg\bin;' + $env:PATH
//   $env:QT_QPA_PLATFORM = 'windows'; $env:SCRCPY_PRO_DEVICE = '192.168.1.190:5555'
//   build\win-release\tests\gui_live_test.exe
//
// What it does, in one case (the steps depend on each other): a controller on a temp config dir
// with the bundled adb (<SP_THIRD_PARTY_DIR>/platform-tools-*) and the stock scrcpy-server 3.3.4;
// startup() without the adb server restart (another client may be using that server); Detect;
// connectTo(<device>, native); Streaming + a presented frame; grabs of the main window and of the
// tab's VideoView into <build>/Testing/logs/gui_live_window.png and gui_live_tab.png (both must
// show the phone's screen); the toolbar's Back and Home buttons; the toolbar screenshot (picker
// pointed into the logs dir, PNG must exist and not be blank); the toolbar's Detach (the same tab
// in a FloatingSessionWindow, its VideoView on a new GL context: grab gui_live_detached.png) and
// the floating window's close button (re-dock after the Console: grab gui_live_redocked.png), both
// grabs must show the phone's screen and the session must stay Streaming; Ctrl+W (keyboard capture released
// first, else the device gets it) closes the tab; Stopped within 5 s; shutdown(); no adb.exe
// child of this process left, no adb process carrying the session's socket name, the jar gone
// from /data/local/tmp and the server process gone from the phone.
//
// The phone sees: the server running (the phone's own screen stays on, show-touches on while
// mirroring), one Back and one Home key press. Set SP_VIDEOVIEW_FORCE_GL_FAIL=1 to compare the
// QPainter fallback inside the GL widget; the output files then get a "_fallback" suffix.

#include "sp/SessionOptions.h"
#include "sp/Settings.h"
#include "sp/adb/AdbClient.h"
#include "sp/session/ScrcpySession.h"
#include "sp/session/ServerDeployer.h"
#include "sp/ui/AppController.h"
#include "sp/ui/ConsoleWidget.h"
#include "sp/ui/FloatingSessionWindow.h"
#include "sp/ui/MainWindow.h"
#include "sp/ui/SessionTab.h"
#include "sp/ui/Sidebar.h"
#include "sp/ui/Theme.h"
#include "sp/ui/VideoView.h"

#include <QApplication>
#include <QDeadlineTimer>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QAction>
#include <QImage>
#include <QMenu>
#include <QPixmap>
#include <QPointer>
#include <QProcess>
#include <QRegularExpression>
#include <QScreen>
#include <QSet>
#include <QSignalSpy>
#include <QTabBar>
#include <QTabWidget>
#include <QTemporaryDir>
#include <QToolButton>
#include <QtTest>

#include <algorithm>
#include <memory>

using sp::ScrcpySession;
using sp::ui::AppController;
using sp::ui::SessionTab;
using State = ScrcpySession::State;

namespace {

constexpr int kDetectTimeoutMs = 20000;
constexpr int kStreamingTimeoutMs = 20000;
constexpr int kFrameTimeoutMs = 5000;
constexpr int kStoppedTimeoutMs = 5000;
constexpr int kShutdownTimeoutMs = 6000;
constexpr int kAdbTimeoutMs = 5000;

// A file below the SDK downloads (SP_THIRD_PARTY_DIR: <repo>/third_party or $SCRCPY_PRO_THIRD_PARTY).
QString thirdPartyPath(const char* relative)
{
    return QFileInfo(QStringLiteral(SP_THIRD_PARTY_DIR "/") + QLatin1String(relative)).absoluteFilePath();
}

QString adbProgram()
{
#ifdef Q_OS_WIN
    return thirdPartyPath("platform-tools-windows/adb.exe");
#else
    return thirdPartyPath("platform-tools-linux/adb");
#endif
}

QString outDir()
{
    return QFileInfo(QStringLiteral(SP_TEST_LOG_DIR)).absoluteFilePath();
}

QString suffix()
{
    return qEnvironmentVariableIntValue("SP_VIDEOVIEW_FORCE_GL_FAIL") == 1 ? QStringLiteral("_fallback") : QString();
}

// Share of pixels that are not (near) black, and whether the image has more than one colour.
struct Ink {
    double nonBlack = 0;
    bool varied = false;
};

Ink inkOf(const QImage& source)
{
    Ink ink;
    if (source.isNull())
        return ink;
    const QImage img = source.convertToFormat(QImage::Format_RGB32);
    const QRgb first = img.pixel(0, 0);
    qint64 lit = 0, total = 0;
    for (int y = 0; y < img.height(); y += 2) {
        const auto* line = reinterpret_cast<const QRgb*>(img.constScanLine(y));
        for (int x = 0; x < img.width(); x += 2) {
            const QRgb p = line[x];
            ++total;
            if (qRed(p) + qGreen(p) + qBlue(p) > 3 * 24)
                ++lit;
            if (p != first)
                ink.varied = true;
        }
    }
    ink.nonBlack = total ? double(lit) / double(total) : 0;
    return ink;
}

// adb.exe processes on this machine as "pid ppid commandline" lines (Win32_Process, which has the
// parent pid that tasklist lacks).
[[maybe_unused]] QStringList adbProcesses()
{
#ifdef Q_OS_WIN
    QProcess ps;
    ps.start(QStringLiteral("powershell"),
             {QStringLiteral("-NoProfile"), QStringLiteral("-Command"),
              QStringLiteral("Get-CimInstance Win32_Process -Filter \"Name='adb.exe'\" | "
                             "ForEach-Object { \"$($_.ProcessId) $($_.ParentProcessId) $($_.CommandLine)\" }")});
    if (!ps.waitForFinished(20000))
        return {QStringLiteral("(powershell timed out)")};
    return QString::fromLocal8Bit(ps.readAllStandardOutput()).split(QLatin1Char('\n'), Qt::SkipEmptyParts);
#else
    return {};
#endif
}

} // namespace

class GuiLiveTest : public QObject {
    Q_OBJECT

    QString m_serial;
    QStringList m_warnings;

private slots:
    void initTestCase()
    {
        m_serial = qEnvironmentVariable("SCRCPY_PRO_DEVICE").trimmed();
        if (m_serial.isEmpty())
            QSKIP("set SCRCPY_PRO_DEVICE=ip:port (and run the exe directly with QT_QPA_PLATFORM=windows)");
        if (QGuiApplication::platformName() == QLatin1String("offscreen"))
            QSKIP("needs the real windowing platform: run the exe directly with QT_QPA_PLATFORM=windows, not via ctest");
        QVERIFY2(QFileInfo::exists(adbProgram()), qPrintable(adbProgram()));
        QVERIFY(QFileInfo::exists(thirdPartyPath("scrcpy-server/scrcpy-server-v3.3.4")));
        QVERIFY(QDir().mkpath(outDir()));
        qApp->setStyleSheet(sp::ui::theme::stylesheet());
        sp::Settings::setLegacyPathForTests(QString());   // never the real launcher's file
        qInfo().noquote() << QStringLiteral("platform %1, output %2").arg(QGuiApplication::platformName(), outDir());
    }

    void mirror_in_tab_then_close_cleanly()
    {
        QTemporaryDir config;
        QVERIFY(config.isValid());
        sp::AdbClient adb(adbProgram());
        auto controller = std::make_unique<AppController>(config.path());
        AppController& c = *controller;
        c.setAdbClient(&adb);
        c.settings()->restartAdbOnLaunch = false;
        c.setServerJarPathForTests(thirdPartyPath("scrcpy-server/scrcpy-server-v3.3.4"));
        sp::SessionOptions options = c.window()->sidebar()->options();
        options.turnScreenOff = false;   // the phone's own screen stays on
        c.window()->sidebar()->setOptions(options);
        sp::ui::MainWindow* w = c.window();
        w->resize(1280, 860);

        const auto console = [&] { return w->console()->plainText(); };
        const auto dumpConsole = [&](const QString& name) {
            QFile f(QDir(outDir()).filePath(name));
            if (f.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text))
                f.write(console().toUtf8());
        };

        QElapsedTimer clock;
        clock.start();
        QSignalSpy detected(&c, &AppController::detectFinished);
        c.startup();
        QVERIFY2(detected.wait(kDetectTimeoutMs), qPrintable(console()));
        const qint64 tDetect = clock.elapsed();
        QVERIFY(w->isVisible());

        clock.restart();
        c.connectTo(m_serial, false);
        QCOMPARE(w->tabs()->count(), 2);
        auto* tab = qobject_cast<SessionTab*>(w->tabs()->widget(1));
        QVERIFY(tab);
        QCOMPARE(w->tabs()->currentIndex(), 1);
        ScrcpySession* session = tab->session();
        QVERIFY(session);
        int frames = 0;
        connect(session, &ScrcpySession::frameReady, this, [&frames] { ++frames; });

        const bool streaming = QTest::qWaitFor(
            [&] { return session->state() == State::Streaming || session->state() == State::Stopped; }, kStreamingTimeoutMs);
        dumpConsole(QStringLiteral("gui_live_console%1.txt").arg(suffix()));
        QVERIFY2(streaming && session->state() == State::Streaming, qPrintable(console()));
        const qint64 tStreaming = clock.elapsed();
        QVERIFY2(QTest::qWaitFor([&] { return tab->view()->hasFrame(); }, kFrameTimeoutMs), qPrintable(console()));
        const qint64 tFrame = clock.elapsed();
        QTest::qWait(1500);   // a few more frames, the stats label, the layout settling
        QVERIFY(session->state() == State::Streaming);

        // Grabs: the whole window and the video view (QOpenGLWidget::grab renders its FBO).
        const QImage windowShot = w->grab().toImage();
        const QImage tabShot = tab->view()->grab().toImage();
        const QString windowPng = QDir(outDir()).filePath(QStringLiteral("gui_live_window%1.png").arg(suffix()));
        const QString tabPng = QDir(outDir()).filePath(QStringLiteral("gui_live_tab%1.png").arg(suffix()));
        QVERIFY(windowShot.save(windowPng));
        QVERIFY(tabShot.save(tabPng));
        const Ink tabInk = inkOf(tabShot);
        const Ink windowInk = inkOf(windowShot);
        qInfo().noquote() << QStringLiteral("detect %1 ms; connect -> Streaming %2 ms, first frame %3 ms; video %4x%5; "
                                            "view %6x%7 (%8% non-black), window %9x%10 (%11% non-black); %12 frameReady")
                                 .arg(tDetect).arg(tStreaming).arg(tFrame)
                                 .arg(session->videoSize().width()).arg(session->videoSize().height())
                                 .arg(tabShot.width()).arg(tabShot.height()).arg(tabInk.nonBlack * 100, 0, 'f', 1)
                                 .arg(windowShot.width()).arg(windowShot.height()).arg(windowInk.nonBlack * 100, 0, 'f', 1)
                                 .arg(frames);
        QVERIFY2(tabInk.varied && tabInk.nonBlack > 0.02, "the video view grab is blank");
        // The tab bar under the native style follows the dark theme (first run: light tabs, pale titles).
        {
            const QImage bar = w->tabs()->tabBar()->grab().toImage();
            const QRect r = w->tabs()->tabBar()->tabRect(1);
            const QColor fill = bar.pixelColor(r.center().x(), r.top() + 3);
            QVERIFY2(qGray(fill.rgb()) < 80, qPrintable(fill.name()));
        }

        // Toolbar: Back, then Home.
        auto* back = tab->findChild<QToolButton*>(QStringLiteral("backButton"));
        auto* home = tab->findChild<QToolButton*>(QStringLiteral("homeButton"));
        QVERIFY(back && home && back->isVisible() && home->isVisible());
        back->click();
        QTest::qWait(800);
        home->click();
        QTest::qWait(1500);
        QVERIFY2(session->state() == State::Streaming, qPrintable(console()));
        QVERIFY(tab->view()->grab().toImage().save(
            QDir(outDir()).filePath(QStringLiteral("gui_live_tab_after_home%1.png").arg(suffix()))));

        // Toolbar screenshot, the picker pointed into the logs dir.
        const QString shotPath = QDir(outDir()).filePath(QStringLiteral("gui_live_screenshot%1.png").arg(suffix()));
        QFile::remove(shotPath);
        QString suggested;
        tab->setScreenshotPathPicker([&](const QString& s) {
            suggested = s;
            return shotPath;
        });
        auto* shotButton = tab->findChild<QToolButton*>(QStringLiteral("screenshotButton"));
        QVERIFY(shotButton);
        shotButton->click();
        QTRY_VERIFY_WITH_TIMEOUT(QFileInfo::exists(shotPath), 3000);
        const QImage saved(shotPath);
        QVERIFY2(!saved.isNull(), qPrintable(shotPath));
        QCOMPARE(saved.size(), session->videoSize());
        const Ink savedInk = inkOf(saved);
        QVERIFY2(savedInk.varied && savedInk.nonBlack > 0.02, "the saved screenshot is blank");
        qInfo().noquote() << QStringLiteral("screenshot %1x%2 (%3% non-black), suggested %4")
                                 .arg(saved.width()).arg(saved.height()).arg(savedInk.nonBlack * 100, 0, 'f', 1)
                                 .arg(QDir::toNativeSeparators(suggested));

        // Detach: the same tab (and view) in its own window, the GL context recreated. A static
        // screen sends no new frames, so the picture must come from the view's last frame.
        auto* detachButton = tab->findChild<QToolButton*>(QStringLiteral("detachButton"));
        QVERIFY(detachButton && detachButton->isVisible());
        detachButton->click();
        QPointer<sp::ui::FloatingSessionWindow> floating(qobject_cast<sp::ui::FloatingSessionWindow*>(tab->window()));
        QVERIFY(floating);
        QCOMPARE(w->tabs()->count(), 1);
        QVERIFY(QTest::qWaitForWindowExposed(floating));
        QTest::qWait(1500);
        QVERIFY2(session->state() == State::Streaming, qPrintable(console()));
        // On screen, frame included; the buttons that do not fit are in the » menu, by text.
        const QRect frame = floating->frameGeometry();
        const QRect avail = floating->screen()->availableGeometry();
        auto* ext = tab->findChild<QToolButton*>(QStringLiteral("qt_toolbar_ext_button"));
        QVERIFY(ext);
        QStringList overflow, hidden;
        if (ext->isVisible() && ext->menu())
            for (QAction* a : ext->menu()->actions())
                overflow << a->text();
        for (QToolButton* b : tab->findChildren<QToolButton*>())
            if (b->objectName().endsWith(QLatin1String("Button")) && !b->isVisible())
                hidden << b->text();
        qInfo().noquote() << QStringLiteral("floating window frame %1,%2 %3x%4 on available %5,%6 %7x%8; » %9, menu [%10], hidden [%11]")
                                 .arg(frame.x()).arg(frame.y()).arg(frame.width()).arg(frame.height())
                                 .arg(avail.x()).arg(avail.y()).arg(avail.width()).arg(avail.height())
                                 .arg(ext->isVisible() ? QStringLiteral("shown") : QStringLiteral("hidden"))
                                 .arg(overflow.join(QLatin1String(", ")), hidden.join(QLatin1String(", ")));
        QVERIFY2(avail.contains(frame), "the floating window is not fully on screen");
        QVERIFY(floating->width() <= 900);
        QCOMPARE(overflow, hidden);   // every hidden button is in the » menu, in order
        const QImage detachedShot = tab->view()->grab().toImage();
        QVERIFY(detachedShot.save(QDir(outDir()).filePath(QStringLiteral("gui_live_detached%1.png").arg(suffix()))));
        const Ink detachedInk = inkOf(detachedShot);
        QVERIFY(!floating->close());   // re-docks
        QCOMPARE(w->tabs()->count(), 2);
        QCOMPARE(w->tabs()->widget(1), static_cast<QWidget*>(tab));
        QCOMPARE(w->tabs()->currentIndex(), 1);
        QTRY_VERIFY(floating.isNull());
        QTest::qWait(1500);
        QVERIFY2(session->state() == State::Streaming, qPrintable(console()));
        const QImage redockedShot = tab->view()->grab().toImage();
        QVERIFY(redockedShot.save(QDir(outDir()).filePath(QStringLiteral("gui_live_redocked%1.png").arg(suffix()))));
        const Ink redockedInk = inkOf(redockedShot);
        qInfo().noquote() << QStringLiteral("detached view %1x%2 (%3% non-black), re-docked view %4x%5 (%6% non-black)")
                                 .arg(detachedShot.width()).arg(detachedShot.height()).arg(detachedInk.nonBlack * 100, 0, 'f', 1)
                                 .arg(redockedShot.width()).arg(redockedShot.height()).arg(redockedInk.nonBlack * 100, 0, 'f', 1);
        QVERIFY2(detachedInk.varied && detachedInk.nonBlack > 0.02, "the detached video view grab is blank");
        QVERIFY2(redockedInk.varied && redockedInk.nonBlack > 0.02, "the re-docked video view grab is blank");

        // The session's socket name (scrcpy_<scid>) from the deployer's adb command lines.
        QSet<QString> socketNames;
        const QRegularExpression re(QStringLiteral("scrcpy_[0-9a-f]{8}"));
        for (auto it = re.globalMatch(console()); it.hasNext();)
            socketNames.insert(it.next().captured());
        QVERIFY2(!socketNames.isEmpty(), qPrintable(console()));

        // Ctrl+W. Keyboard capture is on by default and sends Ctrl+W to the device while the view
        // has focus, so release it first (the toolbar toggle), as a user would.
        auto* capture = tab->findChild<QToolButton*>(QStringLiteral("captureButton"));
        QVERIFY(capture && capture->isChecked());
        capture->click();
        QVERIFY(!tab->captureKeyboard());
        w->raise();
        w->activateWindow();
        const bool active = QTest::qWaitForWindowActive(w, 3000);
        tab->view()->setFocus();
        QPointer<SessionTab> watchedTab(tab);
        QPointer<ScrcpySession> watchedSession(session);
        clock.restart();
        if (active) {
            QTest::keyClick(tab->view(), Qt::Key_W, Qt::ControlModifier);
        } else {
            // Windows' focus-stealing rule can keep a test window inactive (window shortcuts then
            // never fire); take the same path the shortcut takes.
            qInfo() << "window not active (focus-stealing prevention): tabCloseRequested(1) instead of Ctrl+W";
            emit w->tabs()->tabCloseRequested(1);
        }
        QTRY_VERIFY_WITH_TIMEOUT(watchedSession.isNull() || watchedSession->state() == State::Stopping
                                     || watchedSession->state() == State::Stopped, 1000);
        QTRY_VERIFY2_WITH_TIMEOUT(watchedSession.isNull() || watchedSession->state() == State::Stopped,
                                  qPrintable(console()), kStoppedTimeoutMs);
        QTRY_VERIFY_WITH_TIMEOUT(w->tabs()->count() == 1, kStoppedTimeoutMs);
        const qint64 tStopped = clock.elapsed();
        QTRY_VERIFY(watchedTab.isNull());
        QVERIFY(!c.hasSession(m_serial));
        qInfo().noquote() << QStringLiteral("%1: tab gone %2 ms after close")
                                 .arg(active ? QStringLiteral("Ctrl+W") : QStringLiteral("tabCloseRequested"))
                                 .arg(tStopped);

        clock.restart();
        QSignalSpy done(&c, &AppController::shutdownFinished);
        c.shutdown();
        QVERIFY(done.count() == 1 || done.wait(kShutdownTimeoutMs));
        qInfo().noquote() << QStringLiteral("shutdown finished after %1 ms").arg(clock.elapsed());
        dumpConsole(QStringLiteral("gui_live_console%1.txt").arg(suffix()));
        controller.reset();

        // Fire-and-forget adb calls (forward --remove) may still be finishing.
        QDeadlineTimer settle(5000);
        const auto busy = [&adb] {
            const QList<QProcess*> procs = adb.findChildren<QProcess*>();
            return std::any_of(procs.begin(), procs.end(), [](QProcess* p) { return p->state() != QProcess::NotRunning; });
        };
        while (busy() && !settle.hasExpired())
            QTest::qWait(20);
        QVERIFY(!busy());

#ifdef Q_OS_WIN
        // No adb.exe whose parent is this process, and none carrying our socket name (`adb shell`
        // running the server, the tunnel). The adb server itself stays (its parent is gone).
        const QString ourPid = QString::number(QCoreApplication::applicationPid());
        const QStringList procs = adbProcesses();
        qInfo().noquote() << QStringLiteral("adb.exe processes after shutdown:\n  ") + procs.join(QStringLiteral("\n  "));
        for (const QString& line : procs) {
            const QStringList f = line.trimmed().split(QLatin1Char(' '));
            QVERIFY2(f.size() < 2 || f.at(1) != ourPid, qPrintable(line));
            for (const QString& name : std::as_const(socketNames))
                QVERIFY2(!line.contains(name), qPrintable(line));
        }
#endif

        // The phone: the jar is gone (the server's CleanUp unlinks it) and so is our server process.
        const sp::AdbResult ls = adb.runSync({QStringLiteral("-s"), m_serial, QStringLiteral("shell"), QStringLiteral("ls"),
                                              QStringLiteral("/data/local/tmp")}, kAdbTimeoutMs);
        QVERIFY2(ls.ok(), qPrintable(ls.combined()));
        const QString jarName = QFileInfo(QString::fromLatin1(sp::ServerDeployer::kDeviceJarPath)).fileName();
        QVERIFY2(!ls.stdOut.split(QLatin1Char('\n')).contains(jarName) && !ls.stdOut.contains(jarName), qPrintable(ls.stdOut));
        sp::AdbResult ps;
        const auto serverGone = [&] {
            ps = adb.runSync({QStringLiteral("-s"), m_serial, QStringLiteral("shell"), QStringLiteral("ps"), QStringLiteral("-A"),
                              QStringLiteral("-o"), QStringLiteral("ARGS")}, kAdbTimeoutMs);
            return ps.ok() && std::none_of(socketNames.cbegin(), socketNames.cend(), [&](const QString& n) {
                       return ps.stdOut.contains(QStringLiteral("scid=") + n.mid(int(qstrlen("scrcpy_"))));
                   });
        };
        QVERIFY2(QTest::qWaitFor(serverGone, 3000), qPrintable(ps.combined()));
        qInfo().noquote() << QStringLiteral("clean: %1 not in /data/local/tmp, no server process or adb child left for %2")
                                 .arg(jarName, QStringList(socketNames.values()).join(QLatin1String(", ")));
    }
};

QTEST_MAIN(GuiLiveTest)
#include "gui_live_test.moc"
