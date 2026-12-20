#include "sp/DeviceStore.h"
#include "sp/SessionOptions.h"
#include "sp/Settings.h"
#include "sp/adb/AdbClient.h"
#include "sp/protocol/Constants.h"
#include "sp/protocol/ControlMessage.h"
#include "sp/session/ScrcpySession.h"
#include "sp/ui/AppController.h"
#include "sp/ui/AudioOutput.h"
#include "sp/ui/ConsoleWidget.h"
#include "sp/ui/DeviceRow.h"
#include "sp/ui/DualSessionPage.h"
#include "sp/ui/ExternalSessionManager.h"
#include "sp/ui/FloatingSessionWindow.h"
#include "sp/ui/HidKeyMap.h"
#include "sp/ui/LayoutDialog.h"
#include "sp/ui/MainWindow.h"
#include "sp/ui/NativeSessionManager.h"
#include "sp/ui/Fonts.h"
#include "sp/ui/SessionTab.h"
#include "sp/ui/StatsOverlay.h"
#include "sp/ui/Sidebar.h"
#include "sp/ui/Theme.h"
#include "sp/ui/VideoView.h"

extern "C" {
#include <libavformat/avformat.h>
#include <libavutil/log.h>
}

#include <QApplication>
#include <QCheckBox>
#include <QDeadlineTimer>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHostAddress>
#include <QImage>
#include <QLabel>
#include <QLineEdit>
#include <QMenu>
#include <QProcess>
#include <QPushButton>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QSignalSpy>
#include <QTabBar>
#include <QTabWidget>
#include <QTcpServer>
#include <QTimer>
#include <QWheelEvent>
#include <QTemporaryDir>
#include <QToolButton>
#include <QWindow>
#include <QtEndian>
#include <QtTest>

#include <algorithm>
#include <memory>

using sp::ScrcpySession;
using sp::ui::AppController;
using sp::ui::DualSessionPage;
using sp::ui::FloatingSessionWindow;
using sp::ui::SessionTab;
using State = ScrcpySession::State;

namespace {

const QString kFakeAdb = QStringLiteral(TESTS_DIR "/fake_adb.py");
const QString kSerial = QStringLiteral("192.168.1.190:5555");
const QString kPixelSerial = QStringLiteral("2B141FDH2004G3");
const QString kSecondEndpoint = QStringLiteral("192.168.1.191:5555");   // FAKE_ADB_DEVICES=two: a Pixel 7
const QString kSecondSerial = QStringLiteral("37011FDJH000A7");
const QString kJar = QStringLiteral("C:/fake/scrcpy-server-v3.3.4");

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

quint16 freePort()
{
    QTcpServer probe;
    if (!probe.listen(QHostAddress::LocalHost, 0))
        return 0;
    return probe.serverPort();
}

// Lines of the fake adb's invocation log that are exactly `adb connect <endpoint>`.
int adbConnectCount(const QString& logPath, const QString& endpoint)
{
    QFile f(logPath);
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text))
        return 0;
    const QStringList lines = QString::fromUtf8(f.readAll()).split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    const QString wanted = QStringLiteral("connect ") + endpoint;
    return int(std::count_if(lines.cbegin(), lines.cend(), [&](const QString& l) { return l.trimmed() == wanted; }));
}

// Every line of the fake adb's invocation log (the args joined by spaces), in order.
QStringList adbLogLines(const QString& logPath)
{
    QFile f(logPath);
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text))
        return {};
    QStringList lines = QString::fromUtf8(f.readAll()).split(QLatin1Char('\n'), Qt::SkipEmptyParts);
    for (QString& l : lines)
        l = l.trimmed();
    return lines;
}

QByteArray readBytes(const QString& path)
{
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
}

bool adbBusy(sp::AdbClient* adb)
{
    const QList<QProcess*> procs = adb->findChildren<QProcess*>();
    return std::any_of(procs.begin(), procs.end(), [](QProcess* p) { return p->state() != QProcess::NotRunning; });
}

// Fire-and-forget adb calls (e.g. "forward --remove") may still run after a session stopped.
void settleAdb(sp::AdbClient* adb)
{
    QDeadlineTimer deadline(5000);
    while (adbBusy(adb) && !deadline.hasExpired())
        QTest::qWait(20);
    for (QProcess* p : adb->findChildren<QProcess*>()) {
        if (p->state() != QProcess::NotRunning) {
            p->kill();
            p->waitForFinished(3000);
        }
    }
}

template <typename T>
T* child(QWidget* w, const char* name)
{
    return w->findChild<T*>(QLatin1String(name));
}

// One ScrcpySession (fake adb in forward mode + fake server) shown in a SessionTab.
struct TabRig {
    std::unique_ptr<sp::AdbClient> adb;
    std::unique_ptr<ScrcpySession> session;
    std::unique_ptr<SessionTab> tab;
    QStringList logs;

    TabRig(const sp::SessionOptions& options, quint16 port)
        : adb(std::make_unique<sp::AdbClient>(QStringLiteral(TESTS_PYTHON), QStringList{kFakeAdb}))
        , session(std::make_unique<ScrcpySession>(adb.get(), kSerial, options, kJar))
    {
        session->setPortRange(port, port);
        QObject::connect(session.get(), &ScrcpySession::log, session.get(), [this](const QString& l) { logs << l; });
        tab = std::make_unique<SessionTab>(session.get(), nullptr);
        tab->resize(420, 760);
        tab->show();
    }

    ~TabRig()
    {
        tab.reset();
        session.reset();   // joins the threads, kills the fake server
        settleAdb(adb.get());
    }

    bool streaming(int timeoutMs = 8000)
    {
        QDeadlineTimer deadline(timeoutMs);
        while (!deadline.hasExpired()) {
            if (session->state() == State::Streaming && tab->view()->hasFrame())
                return true;
            QTest::qWait(20);
        }
        return false;
    }

    QString trace() const { return logs.join(QLatin1Char('\n')); }
};

// A controller on a temp config dir that talks to fake_adb.py and opens native tabs on the fake
// server's port.
struct AppRig {
    explicit AppRig(const QString& dir, quint16 port)
        : controller(std::make_unique<AppController>(dir))
    {
        controller->setAdbClient(&adb);
        controller->settings()->restartAdbOnLaunch = false;
        controller->setServerJarPathForTests(kJar);
        controller->setNativePortRangeForTests(port, port);
    }

    ~AppRig()
    {
        controller.reset();   // stops (joins) every native session
        settleAdb(&adb);
    }

    bool startAndDetect()
    {
        QSignalSpy detected(controller.get(), &AppController::detectFinished);
        controller->startup();
        return detected.wait(10000);
    }

    QString console() const { return controller->window()->console()->plainText(); }
    QTabWidget* tabs() const { return controller->window()->tabs(); }
    SessionTab* sessionTab(int index) const { return qobject_cast<SessionTab*>(tabs()->widget(index)); }

    const sp::ui::SidebarDevice* row(const QString& serial) const
    {
        for (sp::ui::DeviceRow* r : controller->window()->sidebar()->findChildren<sp::ui::DeviceRow*>())
            if (r->device().serialOrEndpoint == serial)
                return &r->device();
        return nullptr;
    }

    sp::AdbClient adb{QStringLiteral(TESTS_PYTHON), {kFakeAdb}};
    std::unique_ptr<AppController> controller;
};

// A live Toast whose labels contain `text`.
bool toastShown(const QString& text)
{
    for (QWidget* w : QApplication::topLevelWidgets()) {
        if (!w->inherits("sp::ui::Toast") || !w->isVisible())
            continue;
        for (const QLabel* l : w->findChildren<QLabel*>())
            if (l->text().contains(text))
                return true;
    }
    return false;
}

// The video packets of a recorded file and whether the first one is a key frame; -1 = unreadable.
int probePackets(const QString& path, bool* firstIsKey)
{
    *firstIsKey = false;
    AVFormatContext* ctx = nullptr;
    if (avformat_open_input(&ctx, path.toUtf8().constData(), nullptr, nullptr) < 0)
        return -1;
    int packets = -1;
    if (avformat_find_stream_info(ctx, nullptr) >= 0) {
        packets = 0;
        AVPacket* pkt = av_packet_alloc();
        while (av_read_frame(ctx, pkt) >= 0) {
            if (packets++ == 0)
                *firstIsKey = (pkt->flags & AV_PKT_FLAG_KEY) != 0;
            av_packet_unref(pkt);
        }
        av_packet_free(&pkt);
    }
    avformat_close_input(&ctx);
    return packets;
}

// Share of the pixels that are not near black.
double litShare(const QImage& source)
{
    if (source.isNull())
        return 0;
    const QImage img = source.convertToFormat(QImage::Format_RGB32);
    qint64 lit = 0, total = 0;
    for (int y = 0; y < img.height(); ++y)
        for (int x = 0; x < img.width(); ++x) {
            const QRgb p = img.pixel(x, y);
            ++total;
            if (qRed(p) + qGreen(p) + qBlue(p) > 3 * 24)
                ++lit;
        }
    return total ? double(lit) / double(total) : 0;
}

// Two phones, each on a fake server of its own (the port goes by environment, so one at a time).
struct DualRig : AppRig {
    explicit DualRig(const QString& dir)
        : AppRig(dir, 0)
    {
        sp::SessionOptions options = controller->window()->sidebar()->options();
        options.turnScreenOff = false;   // no SET_DISPLAY_POWER in the control dumps
        controller->window()->sidebar()->setOptions(options);
        controller->window()->resize(1400, 800);
    }

    // The next connect's server: a fresh port, its control bytes in `dump`.
    void nextServer(const QString& dump = {})
    {
        const quint16 port = freePort();
        qputenv("FAKE_SCRCPY_PORT", QByteArray::number(port));
        qputenv("FAKE_SCRCPY_FLAGS", dump.isEmpty() ? QByteArray() : QStringLiteral("--dump-control \"%1\"").arg(dump).toLocal8Bit());
        controller->setNativePortRangeForTests(port, port);
    }

    bool streaming(const QString& serial)
    {
        QDeadlineTimer deadline(8000);
        while (!deadline.hasExpired()) {
            SessionTab* t = tabOf(serial);
            if (t && t->session()->state() == State::Streaming && t->view()->hasFrame())
                return true;
            QTest::qWait(20);
        }
        return false;
    }

    bool connectPhone(const QString& serial, const QString& dump = {})
    {
        nextServer(dump);
        controller->connectTo(serial, false);
        return streaming(serial);
    }

    // Docked, paired or floating.
    SessionTab* tabOf(const QString& serial) const
    {
        for (QWidget* top : QApplication::topLevelWidgets()) {
            QList<SessionTab*> found = top->findChildren<SessionTab*>();
            for (SessionTab* t : found)
                if (t->session() && t->session()->serial() == serial)
                    return t;
        }
        return nullptr;
    }

    DualSessionPage* page() const
    {
        for (int i = 1; i < tabs()->count(); ++i)
            if (auto* p = qobject_cast<DualSessionPage*>(tabs()->widget(i)))
                return p;
        return nullptr;
    }
};

FloatingSessionWindow* floatingOf(SessionTab* tab)
{
    return qobject_cast<FloatingSessionWindow*>(tab->window());
}

sp::SessionOptions quietOptions()
{
    sp::SessionOptions options;
    options.turnScreenOff = false;   // no SET_DISPLAY_POWER in the control dump
    return options;
}

} // namespace

class SessionTabTest : public QObject {
    Q_OBJECT

    QTemporaryDir m_dir;
    int m_counter = 0;
    quint16 m_port = 0;

private slots:
    void initTestCase()
    {
        g_prevHandler = qInstallMessageHandler(&filteringHandler);
        av_log_set_level(AV_LOG_ERROR);   // pristine output from the recordings' muxers
        qApp->setStyleSheet(sp::ui::theme::stylesheet());
    }
    void cleanupTestCase() { qInstallMessageHandler(g_prevHandler); }

    void init()
    {
        QTest::failOnWarning(QRegularExpression(QStringLiteral(".*")));
        QVERIFY(m_dir.isValid());
        sp::Settings::setLegacyPathForTests(QString());   // never the real launcher's file
        ++m_counter;
        qputenv("FAKE_ADB_SCENARIO", "noreverse");   // forward mode
        m_port = freePort();
        QVERIFY(m_port != 0);
        qputenv("FAKE_SCRCPY_PORT", QByteArray::number(m_port));
        qunsetenv("FAKE_SCRCPY_FLAGS");
        qunsetenv("FAKE_ADB_LOG");
        qunsetenv("FAKE_ADB_DEVICES");
    }

    void cleanup()
    {
        qunsetenv("FAKE_ADB_DEVICES");
        qunsetenv("FAKE_ADB_SCENARIO");
        qunsetenv("FAKE_SCRCPY_PORT");
        qunsetenv("FAKE_SCRCPY_FLAGS");
        qunsetenv("FAKE_ADB_LOG");
    }

    void tab_translates_touch_to_control_bytes()
    {
        const QString dump = m_dir.filePath(QStringLiteral("touch-%1.bin").arg(m_counter));
        qputenv("FAKE_SCRCPY_FLAGS", QStringLiteral("--dump-control \"%1\"").arg(dump).toLocal8Bit());
        TabRig rig(quietOptions(), m_port);
        rig.session->start();
        QVERIFY2(rig.streaming(), qPrintable(rig.trace()));

        sp::ui::VideoView* view = rig.tab->view();
        const QPoint center = view->rect().center();
        QTest::mousePress(view, Qt::LeftButton, {}, center);
        QTest::mouseRelease(view, Qt::LeftButton, {}, center);

        QTRY_COMPARE_WITH_TIMEOUT(readBytes(dump).size(), 64, 3000);
        QTest::qWait(200);
        const QByteArray bytes = readBytes(dump);
        QCOMPARE(bytes.size(), 64);
        for (int i = 0; i < 2; ++i) {
            const char* msg = bytes.constData() + i * 32;
            QCOMPARE(quint8(msg[0]), quint8(sp::proto::ControlType::InjectTouch));
            QCOMPARE(quint8(msg[1]), quint8(i == 0 ? sp::proto::MotionAction::Down : sp::proto::MotionAction::Up));
            QCOMPARE(qFromBigEndian<quint64>(msg + 2), sp::proto::kPointerGenericFinger);
        }
        // Up has pressure 0, Down pressure 1 (u16 fixed point at offset 22).
        QCOMPARE(qFromBigEndian<quint16>(bytes.constData() + 22), quint16(0xFFFF));
        QCOMPARE(qFromBigEndian<quint16>(bytes.constData() + 32 + 22), quint16(0));
    }

    // "Physical Keyboard (UHID)" in a tab: UHID_CREATE at connect, then one 8-byte report per key
    // change instead of key events and text.
    void uhid_keyboard_creates_the_device_and_sends_reports()
    {
        const QString dump = m_dir.filePath(QStringLiteral("uhid-%1.bin").arg(m_counter));
        qputenv("FAKE_SCRCPY_FLAGS", QStringLiteral("--dump-control \"%1\"").arg(dump).toLocal8Bit());
        sp::SessionOptions options = quietOptions();
        options.keyboard = sp::SessionOptions::Keyboard::Uhid;
        TabRig rig(options, m_port);
        rig.session->start();
        QVERIFY2(rig.streaming(), qPrintable(rig.trace()));
        QVERIFY(rig.session->usesHidKeyboard());
        QVERIFY2(rig.logs.join(QLatin1Char('\n')).contains(QStringLiteral("keyboard: UHID")), qPrintable(rig.trace()));

        sp::ui::VideoView* view = rig.tab->view();
        QTest::keyClick(view, Qt::Key_A, Qt::ShiftModifier);   // Shift down, A down, A up, Shift up

        const QByteArray descriptor = sp::HidKeyboard::reportDescriptor();
        const QByteArray create = sp::proto::uhidCreate(1, 0, 0, {}, descriptor);
        // The host's CapsLock / NumLock, when on, are tapped first (two reports each).
        const int lockReports = int(sp::ui::hostLockKeysOn().size()) * 2;
        const int reportSize = 5 + 8;
        const int expected = int(create.size()) + (lockReports + 4) * reportSize;
        QTRY_COMPARE_WITH_TIMEOUT(int(readBytes(dump).size()), expected, 3000);
        QTest::qWait(200);
        const QByteArray bytes = readBytes(dump);
        QCOMPARE(int(bytes.size()), expected);
        QCOMPARE(bytes.left(create.size()), create);
        QByteArray typed = bytes.mid(create.size() + lockReports * reportSize);
        const auto report = [](const char* hexReport) {
            return sp::proto::uhidInput(1, QByteArray::fromHex(hexReport));
        };
        QCOMPARE(typed, report("0200000000000000") + report("0200040000000000")
                            + report("0200000000000000") + report("0000000000000000"));
    }

    // "Forward Audio": the tab plays the session's PCM and offers Mute. Whether a sink opens
    // depends on the machine (none in CI): either way nothing fails and Mute is remembered.
    void audio_tab_has_an_output_and_a_mute_button()
    {
        {
            TabRig plain(quietOptions(), m_port);
            QVERIFY(!plain.tab->audioOutput());
            QVERIFY(!child<QToolButton>(plain.tab.get(), "muteButton")->isVisibleTo(plain.tab.get()));
        }
        sp::SessionOptions options = quietOptions();
        options.audio = true;
        TabRig rig(options, m_port);
        sp::ui::AudioOutput* out = rig.tab->audioOutput();
        QVERIFY(out);
        auto* mute = child<QToolButton>(rig.tab.get(), "muteButton");
        QVERIFY(mute && mute->isCheckable());
        QStringList tabLogs;
        QObject::connect(rig.tab.get(), &SessionTab::log, rig.tab.get(), [&](const QString& l) { tabLogs << l; });
        qint64 received = 0;
        QObject::connect(rig.session.get(), &ScrcpySession::audioData, rig.session.get(),
                         [&](const QByteArray& d) { received += d.size(); });
        rig.session->start();
        QVERIFY2(rig.streaming(), qPrintable(rig.trace()));
        QTRY_VERIFY2_WITH_TIMEOUT(received > 50 * 960 * 4 - 4000, qPrintable(rig.trace()), 5000);   // the fake's second of Opus
        // Drift correction: on target unchanged, at most 0.5 % faster or slower.
        QCOMPARE(sp::ui::AudioOutput::ratioFor(sp::ui::AudioOutput::kTargetMs), 1.0);
        QCOMPARE(sp::ui::AudioOutput::ratioFor(sp::ui::AudioOutput::kTargetMs + 10), 1.0025);
        QCOMPARE(sp::ui::AudioOutput::ratioFor(500), 1.005);
        QCOMPARE(sp::ui::AudioOutput::ratioFor(0), 0.995);
        if (out->isPlaying())
            QVERIFY(out->droppedBytes() < received);   // most of it reached the sink
        else
            QVERIFY2(tabLogs.join(QLatin1Char(' ')).contains(QStringLiteral("the mirror stays silent")),
                     qPrintable(tabLogs.join(QLatin1Char(' '))));
        QVERIFY(!out->isMuted());
        mute->click();
        QVERIFY(out->isMuted());
        mute->click();
        QVERIFY(!out->isMuted());

        rig.session->stop();
        QTRY_VERIFY_WITH_TIMEOUT(rig.session->state() == State::Stopped, 4000);
        QVERIFY(!out->isPlaying());
    }

    void toolbar_home_sends_keycode_3_down_up()
    {
        const QString dump = m_dir.filePath(QStringLiteral("home-%1.bin").arg(m_counter));
        qputenv("FAKE_SCRCPY_FLAGS", QStringLiteral("--dump-control \"%1\"").arg(dump).toLocal8Bit());
        TabRig rig(quietOptions(), m_port);
        rig.session->start();
        QVERIFY2(rig.streaming(), qPrintable(rig.trace()));

        auto* home = child<QToolButton>(rig.tab.get(), "homeButton");
        QVERIFY(home);
        QVERIFY(home->focusPolicy() == Qt::NoFocus);   // the view keeps the keyboard
        home->click();
        const QByteArray expected = sp::proto::injectKeycode(sp::proto::KeyAction::Down, sp::proto::akey::Home, 0, 0)
                                    + sp::proto::injectKeycode(sp::proto::KeyAction::Up, sp::proto::akey::Home, 0, 0);
        QCOMPARE(sp::proto::akey::Home, 3);
        QTRY_COMPARE_WITH_TIMEOUT(readBytes(dump), expected, 3000);

        auto* back = child<QToolButton>(rig.tab.get(), "backButton");
        QVERIFY(back);
        back->click();
        const QByteArray withBack = expected
            + sp::proto::injectKeycode(sp::proto::KeyAction::Down, sp::proto::akey::Back, 0, 0)
            + sp::proto::injectKeycode(sp::proto::KeyAction::Up, sp::proto::akey::Back, 0, 0);
        QTRY_COMPARE_WITH_TIMEOUT(readBytes(dump), withBack, 3000);

        auto* rotate = child<QToolButton>(rig.tab.get(), "rotateButton");
        QVERIFY(rotate);
        rotate->click();
        QTRY_COMPARE_WITH_TIMEOUT(readBytes(dump), withBack + sp::proto::rotateDevice(), 3000);
    }

    void state_overlay_text()
    {
        {   // Deploying -> (Connecting) -> Streaming: the overlay goes away
            TabRig rig(quietOptions(), m_port);
            auto* overlay = child<QWidget>(rig.tab.get(), "overlay");
            auto* label = child<QLabel>(rig.tab.get(), "overlayLabel");
            auto* retry = child<QPushButton>(rig.tab.get(), "retryButton");
            QVERIFY(overlay && label && retry);
            QCOMPARE(label->textFormat(), Qt::PlainText);   // shows server/adb error text
            rig.session->start();
            QCOMPARE(label->text(), QStringLiteral("Deploying…"));
            QVERIFY(overlay->isVisible());
            QVERIFY(!retry->isVisible());
            QVERIFY2(rig.streaming(), qPrintable(rig.trace()));
            QTRY_VERIFY(!overlay->isVisible());
        }
        {   // the server dies: "Reconnecting (attempt 1/3)…" (10 fps: 20 frames outlast the handshake under load)
            qputenv("FAKE_SCRCPY_FLAGS", "--rate 10 --exit-after 20");
            TabRig rig(quietOptions(), m_port);
            auto* label = child<QLabel>(rig.tab.get(), "overlayLabel");
            rig.session->start();
            QTRY_COMPARE_WITH_TIMEOUT(label->text(), QStringLiteral("Reconnecting (attempt 1/3)…"), 8000);
            QVERIFY(child<QWidget>(rig.tab.get(), "overlay")->isVisible());
            qunsetenv("FAKE_SCRCPY_FLAGS");
        }
        {   // a terminal failure: "Error: …" with Retry, which starts the session again
            qputenv("FAKE_ADB_SCENARIO", "pushfail");
            TabRig rig(quietOptions(), m_port);
            auto* label = child<QLabel>(rig.tab.get(), "overlayLabel");
            auto* retry = child<QPushButton>(rig.tab.get(), "retryButton");
            rig.session->start();
            QTRY_VERIFY_WITH_TIMEOUT(rig.session->state() == State::Stopped, 5000);
            QVERIFY2(label->text().startsWith(QStringLiteral("Error: ")), qPrintable(label->text()));
            QVERIFY2(label->text().contains(QStringLiteral("push")), qPrintable(label->text()));
            QVERIFY(retry->isVisible());
            retry->click();
            QCOMPARE(rig.session->state(), State::Deploying);
            QCOMPARE(label->text(), QStringLiteral("Deploying…"));
            QVERIFY(!retry->isVisible());
            QTRY_VERIFY_WITH_TIMEOUT(rig.session->state() == State::Stopped, 5000);
            QVERIFY(retry->isVisible());
        }
    }

    void stats_overlay_format()
    {
        using sp::ui::StatsOverlay;
        ScrcpySession::Stats stats;
        stats.fps = 29.94;
        stats.mbps = 1.2149;
        stats.skippedFrames = 0;
        stats.size = QSize(488, 1080);
        QCOMPARE(StatsOverlay::format(stats, 0), QStringLiteral("488x1080 · 29.9 fps · 1.21 Mbps · 0 skipped · attempt 0"));
        stats.fps = 0;   // a static screen: the encoder legitimately stops
        stats.mbps = 0;
        stats.skippedFrames = 7;
        QCOMPARE(StatsOverlay::format(stats, 2), QStringLiteral("488x1080 · 0.0 fps · 0.00 Mbps · 7 skipped · attempt 2"));
        QCOMPARE(StatsOverlay::format(ScrcpySession::Stats{}, 0), QStringLiteral("0x0 · 0.0 fps · 0.00 Mbps · 0 skipped · attempt 0"));
    }

    void stats_overlay_toggle_and_text()
    {
        qputenv("FAKE_SCRCPY_FLAGS", "--rate 10");
        TabRig rig(quietOptions(), m_port);
        auto* overlay = child<QLabel>(rig.tab.get(), "statsOverlay");
        auto* button = child<QToolButton>(rig.tab.get(), "statsButton");
        QVERIFY(overlay && button);
        QVERIFY(!overlay->isVisible());   // hidden by default
        QVERIFY(!button->isChecked());
        QVERIFY(!rig.tab->showStats());
        QCOMPARE(overlay->textFormat(), Qt::PlainText);
        QVERIFY(overlay->testAttribute(Qt::WA_TransparentForMouseEvents));
        QCOMPARE(overlay->focusPolicy(), Qt::NoFocus);
        QVERIFY(overlay->parentWidget() == rig.tab->view()->parentWidget());   // a sibling, not drawn in GL
        QVERIFY(!child<QLabel>(rig.tab.get(), "statsLabel"));                   // the toolbar readout is gone

        rig.session->start();
        QVERIFY2(rig.streaming(), qPrintable(rig.trace()));
        QSignalSpy toggled(rig.tab.get(), &SessionTab::statsToggled);
        button->click();
        QVERIFY(overlay->isVisible());
        QVERIFY(rig.tab->showStats());
        QCOMPARE(toggled.count(), 1);
        QCOMPARE(toggled.first().first().toBool(), true);
        const QPoint topLeft = overlay->geometry().topLeft() - rig.tab->view()->geometry().topLeft();   // siblings
        QVERIFY2(topLeft.x() < 20 && topLeft.y() < 20, qPrintable(QStringLiteral("%1,%2").arg(topLeft.x()).arg(topLeft.y())));

        const QRegularExpression re(QStringLiteral("^\\d+x\\d+ · \\d+\\.\\d fps · \\d+\\.\\d+ Mbps · \\d+ skipped · attempt \\d+$"));
        QTRY_VERIFY2_WITH_TIMEOUT(re.match(overlay->text()).hasMatch() && !overlay->text().startsWith(QStringLiteral("0x0")),
                                  qPrintable(overlay->text()), 3000);
        QSignalSpy stats(rig.session.get(), &ScrcpySession::statsChanged);
        QVERIFY(stats.wait(2000));   // once per second, from statsChanged
        QCOMPARE(overlay->text(), sp::ui::StatsOverlay::format(rig.session->stats(), rig.session->attempt()));
        const QSize size = rig.session->stats().size;
        QVERIFY(overlay->text().startsWith(QStringLiteral("%1x%2 · ").arg(size.width()).arg(size.height())));

        // 0.0 fps is normal (static screen): same look, no alarm colouring.
        auto* statsOverlay = qobject_cast<sp::ui::StatsOverlay*>(overlay);
        QVERIFY(statsOverlay);
        const QString style = overlay->styleSheet();
        const QPalette palette = overlay->palette();
        statsOverlay->setStats(ScrcpySession::Stats{0, 0, 0, QSize(488, 1080)}, 0);
        QCOMPARE(overlay->text(), QStringLiteral("488x1080 · 0.0 fps · 0.00 Mbps · 0 skipped · attempt 0"));
        QCOMPARE(overlay->styleSheet(), style);
        QVERIFY(overlay->palette() == palette);

        button->click();
        QVERIFY(!overlay->isVisible());
        QVERIFY(!rig.tab->showStats());
        QCOMPARE(toggled.count(), 2);
        rig.tab->setShowStats(true);   // programmatic: no statsToggled
        QVERIFY(overlay->isVisible());
        QVERIFY(button->isChecked());
        QCOMPARE(toggled.count(), 2);
        qunsetenv("FAKE_SCRCPY_FLAGS");
    }

    void stats_overlay_ignores_mouse()
    {
        TabRig rig(quietOptions(), m_port);
        rig.tab->resize(760, 300);   // the landscape test video fills the height: the overlay lies over video
        rig.session->start();
        QVERIFY2(rig.streaming(), qPrintable(rig.trace()));
        rig.tab->setShowStats(true);
        auto* overlay = child<QLabel>(rig.tab.get(), "statsOverlay");
        QVERIFY(overlay && overlay->isVisible());
        QTRY_VERIFY_WITH_TIMEOUT(!overlay->text().startsWith(QStringLiteral("0x0")), 3000);

        sp::ui::VideoView* view = rig.tab->view();
        const QRect overlayInView = overlay->geometry().translated(-view->geometry().topLeft());   // siblings
        const QRect hit = overlayInView & view->displayedVideoRect();   // a press in the black bars is ignored anyway
        const auto rectText = [](const QRect& r) { return QStringLiteral("%1,%2 %3x%4").arg(r.x()).arg(r.y()).arg(r.width()).arg(r.height()); };
        QVERIFY2(!hit.isEmpty(), qPrintable(QStringLiteral("the overlay (%1) covers no video (%2, view %3)")
                                                .arg(rectText(overlayInView), rectText(view->displayedVideoRect()), rectText(view->rect()))));
        const QPoint inView = hit.center();
        const QPoint inWindow = view->mapTo(rig.tab.get(), inView);
        QCOMPARE(rig.tab->childAt(inWindow), static_cast<QWidget*>(view));

        QSignalSpy touch(view, &sp::ui::VideoView::touch);
        QWindow* window = rig.tab->windowHandle();
        QVERIFY(window);
        QTest::mousePress(window, Qt::LeftButton, {}, inWindow);   // routed like a real click
        QTest::mouseRelease(window, Qt::LeftButton, {}, inWindow);
        QCOMPARE(touch.count(), 2);
        QCOMPARE(touch.at(0).at(0).value<sp::proto::MotionAction>(), sp::proto::MotionAction::Down);
        QCOMPARE(touch.at(1).at(0).value<sp::proto::MotionAction>(), sp::proto::MotionAction::Up);
        QVERIFY(!overlay->hasFocus());
    }

    void stats_toggle_persists_in_settings()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        const QString settingsPath = QDir(dir.path()).filePath(QStringLiteral("settings.json"));
        {
            AppRig rig(dir.path(), m_port);
            QVERIFY(rig.startAndDetect());
            QVERIFY(!rig.controller->settings()->showStats);
            rig.controller->connectTo(kSerial, false);
            SessionTab* tab = rig.sessionTab(1);
            QVERIFY(tab);
            QVERIFY(!tab->showStats());
            child<QToolButton>(tab, "statsButton")->click();
            QVERIFY(tab->showStats());
            QVERIFY(rig.controller->settings()->showStats);
            sp::Settings saved(settingsPath);
            QVERIFY(saved.load());
            QVERIFY(saved.showStats);
        }
        {   // the next tab (a later run) starts with the overlay shown; turning it off is remembered too
            AppRig rig(dir.path(), m_port);
            QVERIFY(rig.controller->settings()->showStats);
            QVERIFY(rig.startAndDetect());
            rig.controller->connectTo(kSerial, false);
            SessionTab* tab = rig.sessionTab(1);
            QVERIFY(tab);
            QVERIFY(tab->showStats());
            QVERIFY(child<QToolButton>(tab, "statsButton")->isChecked());
            QVERIFY(!child<QLabel>(tab, "statsOverlay")->isHidden());
            QTRY_VERIFY2_WITH_TIMEOUT(tab->session()->state() == State::Streaming, qPrintable(rig.console()), 8000);
            child<QToolButton>(tab, "statsButton")->click();
            QVERIFY(child<QLabel>(tab, "statsOverlay")->isHidden());
            sp::Settings saved(settingsPath);
            QVERIFY(saved.load());
            QVERIFY(!saved.showStats);
        }
    }

    void tab_translates_scroll_to_control_bytes()
    {
        const QString dump = m_dir.filePath(QStringLiteral("scroll-%1.bin").arg(m_counter));
        qputenv("FAKE_SCRCPY_FLAGS", QStringLiteral("--dump-control \"%1\"").arg(dump).toLocal8Bit());
        TabRig rig(quietOptions(), m_port);
        rig.session->start();
        QVERIFY2(rig.streaming(), qPrintable(rig.trace()));

        sp::ui::VideoView* view = rig.tab->view();
        const QPointF center = QPointF(view->rect().center());
        QWheelEvent wheel(center, view->mapToGlobal(center), QPoint(), QPoint(0, 120), Qt::NoButton, Qt::NoModifier,
                          Qt::NoScrollPhase, false);   // one notch away from the user
        QApplication::sendEvent(view, &wheel);

        QTRY_COMPARE_WITH_TIMEOUT(readBytes(dump).size(), 21, 3000);
        QTest::qWait(200);
        const QByteArray bytes = readBytes(dump);
        QCOMPARE(bytes.size(), 21);
        QCOMPARE(quint8(bytes[0]), quint8(sp::proto::ControlType::InjectScroll));
        QCOMPARE(qFromBigEndian<qint16>(bytes.constData() + 13), qint16(0));        // hscroll
        QCOMPARE(qFromBigEndian<qint16>(bytes.constData() + 15), qint16(0x0800));   // vscroll: 1 notch / 16
        QCOMPARE(qFromBigEndian<qint32>(bytes.constData() + 17), qint32(0));        // buttons
    }

    void screenshot_writes_png()
    {
        TabRig rig(quietOptions(), m_port);
        QTemporaryDir shots;
        QVERIFY(shots.isValid());
        rig.tab->setScreenshotDir(shots.path());
        QString suggested;
        const QString target = shots.filePath(QStringLiteral("shot.png"));
        rig.tab->setScreenshotPathPicker([&](const QString& s) {
            suggested = s;
            return target;
        });
        QSignalSpy logSpy(rig.tab.get(), &SessionTab::log);
        rig.session->start();
        QVERIFY2(rig.streaming(), qPrintable(rig.trace()));

        rig.tab->saveScreenshot();
        const QFileInfo fi(suggested);
        QCOMPARE(QDir(fi.absolutePath()), QDir(shots.path()));
        QVERIFY2(fi.fileName().startsWith(QStringLiteral("screenshot-192.168.1.190-5555-")), qPrintable(suggested));
        QVERIFY2(fi.fileName().endsWith(QStringLiteral(".png")), qPrintable(suggested));

        QImage image;
        QVERIFY(image.load(target, "PNG"));
        QCOMPARE(image.size(), rig.tab->view()->lastFrame().size());
        QVERIFY(!logSpy.isEmpty());
        QVERIFY2(logSpy.last().at(0).toString().contains(QStringLiteral("Screenshot saved")),
                 qPrintable(logSpy.last().at(0).toString()));

        // Cancelling the dialog writes nothing.
        QFile::remove(target);
        rig.tab->setScreenshotPathPicker([](const QString&) { return QString(); });
        rig.tab->saveScreenshot();
        QVERIFY(!QFile::exists(target));
    }

    void close_tab_stops_session_and_removes_tab()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        AppRig rig(dir.path(), m_port);
        QVERIFY(rig.startAndDetect());
        AppController& c = *rig.controller;

        c.connectTo(kSerial, false);
        QCOMPARE(rig.tabs()->count(), 2);
        SessionTab* tab = rig.sessionTab(1);
        QVERIFY(tab);
        QCOMPARE(rig.tabs()->tabText(1), QStringLiteral("Pixel 8 Pro"));
        QCOMPARE(rig.tabs()->currentIndex(), 1);
        QVERIFY(c.hasSession(kSerial));
        QVERIFY(!rig.console().contains(QStringLiteral("Native tabs land")));
        QTRY_VERIFY2_WITH_TIMEOUT(tab->session()->state() == State::Streaming, qPrintable(rig.console()), 8000);
        QTRY_VERIFY(rig.row(kSerial) && rig.row(kSerial)->connected);
        QVERIFY2(rig.console().contains(QStringLiteral("state: Streaming")), qPrintable(rig.console()));

        QPointer<SessionTab> watched(tab);
        QPointer<ScrcpySession> session(tab->session());
        emit rig.tabs()->tabCloseRequested(1);   // the tab's close button (Ctrl+W takes the same path)
        QCOMPARE(session->state(), State::Stopping);
        QTRY_VERIFY_WITH_TIMEOUT(rig.tabs()->count() == 1, 4000);
        QTRY_VERIFY(watched.isNull());
        QTRY_VERIFY(session.isNull());
        QVERIFY(!c.hasSession(kSerial));
        QTRY_VERIFY(rig.row(kSerial) && !rig.row(kSerial)->connected);
        QTest::qWait(ScrcpySession::kReconnectDelayMs + 300);
        QVERIFY(!rig.console().contains(QStringLiteral("Reconnecting")));
        QCOMPARE(rig.tabs()->count(), 1);
    }

    void fullscreen_and_keyboard_capture()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        AppRig rig(dir.path(), m_port);
        QVERIFY(rig.startAndDetect());
        AppController& c = *rig.controller;
        sp::ui::MainWindow* w = c.window();
        c.connectTo(kSerial, false);
        SessionTab* tab = rig.sessionTab(1);
        QVERIFY(tab);
        QTRY_VERIFY2_WITH_TIMEOUT(tab->session()->state() == State::Streaming, qPrintable(rig.console()), 8000);

        w->activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(w));
        sp::ui::VideoView* view = tab->view();
        view->setFocus();
        QTRY_COMPARE(QApplication::focusWidget(), static_cast<QWidget*>(view));
        QVERIFY(tab->captureKeyboard());   // on by default: window shortcuts go to the device
        QTest::keyClick(view, Qt::Key_F11);
        QVERIFY(!w->isFullscreenMode());

        auto* toolbar = child<QWidget>(tab, "sessionToolbar");
        QVERIFY(toolbar && toolbar->isVisible());
        child<QToolButton>(tab, "fullscreenButton")->click();
        QVERIFY(w->isFullscreenMode());
        QVERIFY(tab->isFullscreen());
        QVERIFY(!toolbar->isVisible());
        auto* hint = child<QLabel>(tab, "fullscreenHint");   // capture is on: how to get out
        QVERIFY(hint && hint->isVisible());
        QCOMPARE(hint->text(), QStringLiteral("Ctrl+Alt+Esc releases the keyboard, then Esc or F11 leaves full screen"));
        QVERIFY(!w->sidebar()->isVisible());
        QVERIFY(!rig.tabs()->tabBar()->isVisible());
        QTest::keyClick(view, Qt::Key_Escape);   // captured: the device gets it
        QVERIFY(w->isFullscreenMode());

        QTest::keyClick(view, Qt::Key_Escape, Qt::ControlModifier | Qt::AltModifier);   // releases the keyboard
        QVERIFY(!tab->captureKeyboard());
        QVERIFY(!child<QToolButton>(tab, "captureButton")->isChecked());
        QTest::keyClick(view, Qt::Key_Escape);
        QVERIFY(!w->isFullscreenMode());
        QVERIFY(!tab->isFullscreen());
        QVERIFY(!hint->isVisible());
        QVERIFY(toolbar->isVisible());
        QVERIFY(w->sidebar()->isVisible());
        QVERIFY(rig.tabs()->tabBar()->isVisible());

        QTest::keyClick(view, Qt::Key_F11);   // window-wide again with capture off; the tab follows
        QVERIFY(w->isFullscreenMode());
        QVERIFY(tab->isFullscreen());
        QVERIFY(!hint->isVisible());   // capture off: Escape and F11 already work
        QTest::keyClick(view, Qt::Key_F11);
        QVERIFY(!w->isFullscreenMode());
        QVERIFY(toolbar->isVisible());

        QTest::keyClick(view, Qt::Key_W, Qt::ControlModifier);   // Ctrl+W closes the session tab
        QTRY_VERIFY_WITH_TIMEOUT(rig.tabs()->count() == 1, 4000);
        QVERIFY(!c.hasSession(kSerial));
    }

    void close_window_stops_native_sessions()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        AppRig rig(dir.path(), m_port);
        QVERIFY(rig.startAndDetect());
        AppController& c = *rig.controller;
        c.connectTo(kSerial, false);
        SessionTab* tab = rig.sessionTab(1);
        QVERIFY(tab);
        QTRY_VERIFY2_WITH_TIMEOUT(tab->session()->state() == State::Streaming, qPrintable(rig.console()), 8000);

        QSignalSpy done(&c, &AppController::shutdownFinished);
        QVERIFY(c.window()->close());
        QVERIFY(done.wait(4000));
        QCOMPARE(done.count(), 1);
        QVERIFY(!c.hasSession(kSerial));
        QCOMPARE(rig.tabs()->count(), 1);
        QVERIFY(!rig.console().contains(QStringLiteral("Reconnecting")));
    }

    void double_click_detaches_and_close_redocks()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        AppRig rig(dir.path(), m_port);
        QVERIFY(rig.startAndDetect());
        AppController& c = *rig.controller;
        sp::ui::MainWindow* w = c.window();
        c.connectTo(kSerial, false);
        SessionTab* tab = rig.sessionTab(1);
        QVERIFY(tab);
        QPointer<ScrcpySession> session(tab->session());
        QTRY_VERIFY2_WITH_TIMEOUT(session->state() == State::Streaming, qPrintable(rig.console()), 8000);
        QTabBar* bar = rig.tabs()->tabBar();
        auto* detach = child<QToolButton>(tab, "detachButton");
        QVERIFY(detach);
        QCOMPARE(detach->text(), QStringLiteral("⇱ Detach"));
        QCOMPARE(detach->focusPolicy(), Qt::NoFocus);

        QTest::mouseDClick(bar, Qt::LeftButton, {}, bar->tabRect(0).center());   // the Console: not detachable
        QTest::qWait(100);
        QCOMPARE(rig.tabs()->count(), 2);
        QVERIFY(!floatingOf(tab));

        QTest::mouseDClick(bar, Qt::LeftButton, {}, bar->tabRect(1).center());
        QTRY_COMPARE(rig.tabs()->count(), 1);
        QPointer<FloatingSessionWindow> win(floatingOf(tab));
        QVERIFY(win);
        QCOMPARE(win->centralWidget(), static_cast<QWidget*>(tab));   // the same widget, reparented
        QCOMPARE(tab->session(), session.data());                     // the same session
        QCOMPARE(win->windowTitle(), QStringLiteral("Pixel 8 Pro — scrcpy pro"));
        QVERIFY(win->isVisible());
        QVERIFY(tab->isVisible());
        QCOMPARE(detach->text(), QStringLiteral("⇲ Dock"));
        QCOMPARE(session->state(), State::Streaming);
        QVERIFY(c.hasSession(kSerial));

        // Another tab opened meanwhile: the re-docked one goes right after the Console.
        auto* other = new QWidget;
        w->addSessionTab(other, QStringLiteral("other"), QColor(Qt::red));
        QVERIFY(!win->close());   // the close button re-docks instead of stopping
        QCOMPARE(rig.tabs()->count(), 3);
        QCOMPARE(rig.tabs()->widget(1), static_cast<QWidget*>(tab));
        QCOMPARE(rig.tabs()->widget(2), other);
        QCOMPARE(rig.tabs()->currentIndex(), 1);
        QCOMPARE(rig.tabs()->tabText(1), QStringLiteral("Pixel 8 Pro"));
        QCOMPARE(tab->window(), static_cast<QWidget*>(w));
        QTRY_VERIFY(win.isNull());
        QCOMPARE(detach->text(), QStringLiteral("⇱ Detach"));
        QCOMPARE(session->state(), State::Streaming);
        rig.tabs()->removeTab(2);
        delete other;

        // The toolbar: Detach, then the same button as Dock.
        detach->click();
        QCOMPARE(rig.tabs()->count(), 1);
        win = floatingOf(tab);
        QVERIFY(win);
        QCOMPARE(detach->text(), QStringLiteral("⇲ Dock"));
        detach->click();
        QCOMPARE(rig.tabs()->count(), 2);
        QCOMPARE(rig.tabs()->widget(1), static_cast<QWidget*>(tab));
        QTRY_VERIFY(win.isNull());
        QTest::qWait(300);
        QCOMPARE(session->state(), State::Streaming);
        QVERIFY(!rig.console().contains(QStringLiteral("Reconnecting")));
    }

    void floating_window_fullscreen()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        AppRig rig(dir.path(), m_port);
        QVERIFY(rig.startAndDetect());
        AppController& c = *rig.controller;
        sp::ui::MainWindow* w = c.window();
        c.connectTo(kSerial, false);
        SessionTab* tab = rig.sessionTab(1);
        QVERIFY(tab);
        QTRY_VERIFY2_WITH_TIMEOUT(tab->session()->state() == State::Streaming, qPrintable(rig.console()), 8000);
        auto* toolbar = child<QWidget>(tab, "sessionToolbar");
        child<QToolButton>(tab, "detachButton")->click();
        QPointer<FloatingSessionWindow> win(floatingOf(tab));
        QVERIFY(win);
        win->activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(win));
        tab->setCaptureKeyboard(false);   // else F11 goes to the device
        sp::ui::VideoView* view = tab->view();
        view->setFocus();
        QTRY_COMPARE(QApplication::focusWidget(), static_cast<QWidget*>(view));

        child<QToolButton>(tab, "fullscreenButton")->click();   // this window, not the main one
        QVERIFY(win->isFullScreen());
        QVERIFY(tab->isFullscreen());
        QVERIFY(!toolbar->isVisible());
        QVERIFY(!w->isFullscreenMode());
        QTest::keyClick(view, Qt::Key_F11);
        QVERIFY(!win->isFullScreen());
        QVERIFY(!tab->isFullscreen());
        QVERIFY(toolbar->isVisible());
        QTest::keyClick(view, Qt::Key_F11);
        QVERIFY(win->isFullScreen());
        QVERIFY(tab->isFullscreen());
        QVERIFY(!w->isFullscreenMode());
        QTest::keyClick(view, Qt::Key_Escape);   // capture off: Escape leaves too
        QVERIFY(!win->isFullScreen());
        QTest::keyClick(view, Qt::Key_F11);
        QVERIFY(win->isFullScreen());

        // The main window's full screen leaves a floating tab alone.
        w->setFullscreenMode(true);
        QVERIFY(tab->isFullscreen());   // still its own window's
        w->setFullscreenMode(false);
        QVERIFY(tab->isFullscreen());
        QVERIFY(win->isFullScreen());

        // Re-docking in full screen: the tab follows the main window (not full screen).
        QVERIFY(!win->close());
        QCOMPARE(rig.tabs()->widget(1), static_cast<QWidget*>(tab));
        QVERIFY(!tab->isFullscreen());
        QVERIFY(toolbar->isVisible());
        QVERIFY(!w->isFullscreenMode());
        QTRY_VERIFY(win.isNull());
        QVERIFY(rig.tabs()->tabBar()->isVisible());
        QCOMPARE(tab->session()->state(), State::Streaming);
    }

    // Found in the bug sweep: in full screen the tab bar shows only on the Console, so a detach
    // there is always of a background tab. Its full screen (that of every docked tab) ending took
    // the main window, and every other docked tab, out of full screen with it.
    void detach_keeps_the_main_window_full_screen()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        AppRig rig(dir.path(), m_port);
        QVERIFY(rig.startAndDetect());
        AppController& c = *rig.controller;
        sp::ui::MainWindow* w = c.window();
        c.connectTo(kSerial, false);
        SessionTab* tab = rig.sessionTab(1);
        QVERIFY(tab);
        QTRY_VERIFY2_WITH_TIMEOUT(tab->session()->state() == State::Streaming, qPrintable(rig.console()), 8000);

        w->setFullscreenMode(true);
        QVERIFY(tab->isFullscreen());
        rig.tabs()->setCurrentIndex(0);   // the Console: the tab bar is back
        QTabBar* bar = rig.tabs()->tabBar();
        QVERIFY(bar->isVisible());
        QTest::mouseDClick(bar, Qt::LeftButton, {}, bar->tabRect(1).center());
        QTRY_COMPARE(rig.tabs()->count(), 1);
        QPointer<FloatingSessionWindow> win(floatingOf(tab));
        QVERIFY(win);
        QVERIFY(w->isFullscreenMode());
        QVERIFY(w->isFullScreen());
        QVERIFY(!tab->isFullscreen());   // its own window is not in full screen
        QVERIFY(!win->isFullScreen());
        QVERIFY(child<QWidget>(tab, "sessionToolbar")->isVisible());

        QVERIFY(!win->close());   // back into the full-screen main window: full screen again
        QCOMPARE(rig.tabs()->widget(1), static_cast<QWidget*>(tab));
        QVERIFY(w->isFullscreenMode());
        QVERIFY(tab->isFullscreen());
        QTRY_VERIFY(win.isNull());
        QCOMPARE(tab->session()->state(), State::Streaming);
    }

    void detach_survives_video_frames()
    {
        // 20 fps: the fixture's 85 packets last about 4 s, enough for both halves.
        qputenv("FAKE_SCRCPY_FLAGS", "--rate 20");
        const auto unsetFlags = qScopeGuard([] { qunsetenv("FAKE_SCRCPY_FLAGS"); });
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        AppRig rig(dir.path(), m_port);
        QVERIFY(rig.startAndDetect());
        AppController& c = *rig.controller;
        c.connectTo(kSerial, false);
        SessionTab* tab = rig.sessionTab(1);
        QVERIFY(tab);
        sp::ui::VideoView* view = tab->view();
        QTRY_VERIFY2_WITH_TIMEOUT(tab->session()->state() == State::Streaming && view->hasFrame(),
                                  qPrintable(rig.console()), 8000);

        child<QToolButton>(tab, "detachButton")->click();
        QPointer<FloatingSessionWindow> win(floatingOf(tab));
        QVERIFY(win);
        QVERIFY(QTest::qWaitForWindowExposed(win));
        // Still presenting while floating: new frames arrive in the floating window's view.
        const qint64 floatingPts = view->lastFrame().ptsUs;
        QTRY_VERIFY_WITH_TIMEOUT(view->lastFrame().ptsUs != floatingPts, 3000);
        QVERIFY(view->presentedFrameSize().isValid());
        // The fixture is a dark home screen (a few light icons): any lit pixel is the picture.
        QVERIFY2(litShare(view->grab().toImage()) > 0, "the floating view is blank");

        QVERIFY(!win->close());
        QCOMPARE(rig.tabs()->widget(1), static_cast<QWidget*>(tab));
        // ... and after re-docking, in the docked view.
        const qint64 dockedPts = view->lastFrame().ptsUs;
        QTRY_VERIFY_WITH_TIMEOUT(view->lastFrame().ptsUs != dockedPts, 3000);
        QVERIFY(view->presentedFrameSize().isValid());
        QVERIFY2(litShare(view->grab().toImage()) > 0, "the re-docked view is blank");
        QCOMPARE(tab->session()->state(), State::Streaming);
    }

    // The buttons are a column left of the video, every one the column's width; a short tab puts
    // the last ones behind the » button instead of setting the window's minimum height.
    void toolbar_is_a_column_with_overflow()
    {
        TabRig rig(quietOptions(), m_port);   // not started: only the layout matters
        SessionTab* tab = rig.tab.get();
        tab->resize(800, 2400);
        tab->show();
        QVERIFY(QTest::qWaitForWindowExposed(tab));
        auto* column = child<QWidget>(tab, "sessionToolbar");
        auto* view = child<QWidget>(tab, "videoView");
        QVERIFY(column && view);
        QTRY_VERIFY(view->width() > 0);
        QVERIFY(column->geometry().right() < view->mapTo(tab, QPoint(0, 0)).x());   // left of the video
        QCOMPARE(view->height(), tab->height());                         // the video gets the full height
        auto* ext = tab->findChild<QToolButton*>(QStringLiteral("qt_toolbar_ext_button"));
        QVERIFY(ext);
        QTRY_VERIFY(!ext->isVisible());   // everything fits: no »

        auto* detach = child<QToolButton>(tab, "detachButton");
        auto* home = child<QToolButton>(tab, "homeButton");
        auto* back = child<QToolButton>(tab, "backButton");
        QCOMPARE(detach->x(), home->x());
        QVERIFY(detach->y() < home->y() && home->y() < back->y());   // stacked, Detach on top
        QVERIFY(child<QToolButton>(tab, "volumeUpButton")->y() < child<QToolButton>(tab, "volumeDownButton")->y());
        for (const char* name : {"backButton", "recentsButton", "powerButton", "screenButton", "rotateButton"})
            QVERIFY2(child<QToolButton>(tab, name)->width() == home->width(), name);
        QVERIFY2(column->width() <= 140, qPrintable(QString::number(column->width())));   // a narrow column
        QFont bigger = detach->font();   // what Fonts::apply does: the column widens with the font
        bigger.setPointSize(bigger.pointSize() * 2);
        const int before = home->minimumWidth();
        detach->setFont(bigger);
        QTRY_VERIFY(home->minimumWidth() > before);
        QCOMPARE(home->minimumWidth(), detach->sizeHint().width());

        QVERIFY2(tab->minimumSizeHint().height() <= 360, qPrintable(QString::number(tab->minimumSizeHint().height())));
        tab->resize(800, 300);
        QTRY_VERIFY(ext->isVisible());   // the last buttons are behind »
        QCOMPARE(ext->focusPolicy(), Qt::NoFocus);
        QVERIFY(detach->isVisible());
        QVERIFY(home->isVisible());
        QVERIFY(!child<QToolButton>(tab, "statsButton")->isVisible());
        QVERIFY(tab->height() <= 300);
    }

    // Found by review: buttons added with QToolBar::addWidget() never show up in the » menu, so the
    // ones that did not fit were unreachable. They are actions now: the menu lists and triggers them.
    void overflow_menu_lists_hidden_buttons()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        AppRig rig(dir.path(), m_port);
        QVERIFY(rig.startAndDetect());
        AppController& c = *rig.controller;
        c.connectTo(kSerial, false);
        SessionTab* tab = rig.sessionTab(1);
        QVERIFY(tab);
        QTRY_VERIFY2_WITH_TIMEOUT(tab->session()->state() == State::Streaming, qPrintable(rig.console()), 8000);
        child<QToolButton>(tab, "detachButton")->click();
        QPointer<FloatingSessionWindow> win(floatingOf(tab));
        QVERIFY(win);
        win->resize(640, 320);   // a short floating window
        auto* ext = tab->findChild<QToolButton*>(QStringLiteral("qt_toolbar_ext_button"));
        QVERIFY(ext);
        QTRY_VERIFY(ext->isVisible());
        auto* dock = child<QToolButton>(tab, "detachButton");
        QVERIFY(dock->isVisible());   // first in the bar: Dock never hides behind »
        QCOMPARE(dock->text(), QStringLiteral("⇲ Dock"));
        QVERIFY(!child<QToolButton>(tab, "statsButton")->isVisible());
        QVERIFY(!tab->showStats());
        QVERIFY(ext->menu() && !ext->menu()->actions().isEmpty());   // filled by the layout, before it opens

        // Click »: the menu lists the hidden buttons by text; pick Stats from it.
        QStringList listed;
        QTimer poll;
        poll.setInterval(20);
        connect(&poll, &QTimer::timeout, this, [&] {
            auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
            if (!menu)
                return;
            poll.stop();
            for (QAction* a : menu->actions())
                listed << a->text();
            for (QAction* a : menu->actions())
                if (a->text() == QStringLiteral("Stats"))
                    menu->setActiveAction(a);
            QTest::keyClick(menu, Qt::Key_Return);
        });
        poll.start();
        QTimer::singleShot(3000, &poll, [&] {   // never hang: close whatever is open
            poll.stop();
            if (QWidget* popup = QApplication::activePopupWidget())
                popup->close();
        });
        QTest::mouseClick(ext, Qt::LeftButton);
        QTRY_VERIFY(!listed.isEmpty());
        QVERIFY2(listed.contains(QStringLiteral("Stats")), qPrintable(listed.join(QLatin1Char('|'))));
        QVERIFY2(listed.contains(QStringLiteral("Full")), qPrintable(listed.join(QLatin1Char('|'))));
        QVERIFY2(listed.contains(QStringLiteral("Record")), qPrintable(listed.join(QLatin1Char('|'))));
        QVERIFY2(!listed.contains(QString()), qPrintable(listed.join(QLatin1Char('|'))));   // no textless entries
        QVERIFY(!listed.contains(QStringLiteral("⇲ Dock")));
        QTRY_VERIFY(tab->showStats());   // triggered from the menu
        QVERIFY(child<QToolButton>(tab, "statsButton")->isChecked());
        QVERIFY(child<QLabel>(tab, "statsOverlay")->isVisible());

        dock->click();   // Dock, still on the bar
        QTRY_VERIFY(win.isNull());
        QCOMPARE(rig.tabs()->widget(1), static_cast<QWidget*>(tab));
        QCOMPARE(tab->session()->state(), State::Streaming);
    }

    void floating_window_fits_the_screen()
    {
        qputenv("FAKE_SCRCPY_FLAGS", "--rate 10");   // portrait (216x480) for the first 1.3 s
        const auto unsetFlags = qScopeGuard([] { qunsetenv("FAKE_SCRCPY_FLAGS"); });
        TabRig rig(quietOptions(), m_port);
        rig.session->start();
        QVERIFY2(rig.streaming(), qPrintable(rig.trace()));
        rig.tab->resize(1469, 860);   // a docked tab on a 1920 px screen, as in the live run
        QCoreApplication::processEvents();
        QCOMPARE(rig.tab->view()->presentedFrameSize(), QSize(216, 480));

        auto* win = new FloatingSessionWindow(rig.tab.get());
        const auto giveBack = qScopeGuard([&] {   // the rig deletes the tab
            win->takeTab();
            delete win;
        });
        // A portrait phone gets a narrow window, as tall as the tab was.
        QVERIFY2(win->width() <= 900, qPrintable(QString::number(win->width())));
        QVERIFY(win->width() >= 320);
        QCOMPARE(win->height(), 860);

        // The rest needs exact frame geometry; a real window manager decorates (and may move) the
        // window after it is shown.
        if (QGuiApplication::platformName() != QLatin1String("offscreen"))
            QSKIP("frame geometry depends on the window manager");
        // A tiny fake screen: the window is shrunk and shifted inside it, frame included.
        const QRect tiny(0, 0, 640, 480);
        win->showAt(QPoint(450, 300), tiny);
        QVERIFY(QTest::qWaitForWindowExposed(win));
        QVERIFY2(tiny.contains(win->frameGeometry()), qPrintable(QStringLiteral("%1,%2 %3x%4")
                                                                 .arg(win->frameGeometry().x()).arg(win->frameGeometry().y())
                                                                 .arg(win->frameGeometry().width()).arg(win->frameGeometry().height())));
        QVERIFY(child<QToolButton>(rig.tab.get(), "detachButton")->isVisible());   // Dock is reachable
        const QRect offset(100, 50, 700, 500);   // up-left of a screen that does not start at 0,0
        win->showAt(QPoint(-900, -700), offset);
        QVERIFY(offset.contains(win->frameGeometry()));
        QVERIFY(win->isVisible());
    }

    // Found by review: re-docking while the main window sat in the tray (or minimised) called
    // showNormal(), which dropped a maximised or full-screen state; full screen also went out of
    // step with MainWindow::isFullscreenMode() (the chrome stayed hidden in a normal window).
    void dock_from_tray_keeps_the_window_state()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        AppRig rig(dir.path(), m_port);
        QVERIFY(rig.startAndDetect());
        AppController& c = *rig.controller;
        sp::ui::MainWindow* w = c.window();
        c.connectTo(kSerial, false);
        SessionTab* tab = rig.sessionTab(1);
        QVERIFY(tab);
        QTRY_VERIFY2_WITH_TIMEOUT(tab->session()->state() == State::Streaming, qPrintable(rig.console()), 8000);
        auto* detach = child<QToolButton>(tab, "detachButton");

        const auto toTray = [w] {   // what minimising does with "Minimize to tray" on
            w->setWindowState(w->windowState() | Qt::WindowMinimized);
            w->hide();
        };
        w->showMaximized();
        QTRY_VERIFY(w->isMaximized());
        detach->click();
        QPointer<FloatingSessionWindow> win(floatingOf(tab));
        QVERIFY(win);
        toTray();
        QVERIFY(!win->close());   // re-docks
        QCOMPARE(rig.tabs()->widget(1), static_cast<QWidget*>(tab));
        QVERIFY(w->isVisible());
        QVERIFY(!w->isMinimized());
        QVERIFY(w->isMaximized());
        QTRY_VERIFY(win.isNull());

        detach->click();
        win = floatingOf(tab);
        QVERIFY(win);
        w->setFullscreenMode(true);
        toTray();
        QVERIFY(!win->close());
        QVERIFY(w->isVisible());
        QVERIFY(!w->isMinimized());
        QVERIFY(w->isFullscreenMode());
        QVERIFY(w->isFullScreen());   // in step with isFullscreenMode()
        QVERIFY(tab->isFullscreen());
        QTRY_VERIFY(win.isNull());
        w->setFullscreenMode(false);   // F11 leaves it at once, back to maximised
        QVERIFY(!w->isFullScreen());
        QVERIFY(w->isMaximized());
    }

    // Found by review: F11 puts every docked tab into full screen, and each one took the keyboard
    // focus for its view, so the last tab in serial order, possibly a hidden one, got it: the keys
    // typed at the visible device went to another device.
    void fullscreen_of_a_background_tab_keeps_the_focus()
    {
        sp::AdbClient adb(QStringLiteral(TESTS_PYTHON), {kFakeAdb});
        ScrcpySession a(&adb, kSerial, quietOptions(), kJar);
        ScrcpySession b(&adb, kPixelSerial, quietOptions(), kJar);
        sp::ui::MainWindow w(nullptr, nullptr);
        auto* tabA = new SessionTab(&a, nullptr);
        auto* tabB = new SessionTab(&b, nullptr);
        w.addSessionTab(tabB, QStringLiteral("B"), QColor(Qt::red));
        w.addSessionTab(tabA, QStringLiteral("A"), QColor(Qt::blue));   // current
        w.show();
        QVERIFY(QTest::qWaitForWindowActive(&w));
        tabA->view()->setFocus();
        QTRY_COMPARE(QApplication::focusWidget(), static_cast<QWidget*>(tabA->view()));
        QVERIFY(!tabB->isVisible());

        tabA->setFullscreen(true);
        tabB->setFullscreen(true);   // what NativeSessionManager::syncFullscreen does for every docked tab
        QVERIFY(tabB->isFullscreen());
        QCOMPARE(QApplication::focusWidget(), static_cast<QWidget*>(tabA->view()));

        w.tabs()->setCurrentWidget(tabB);   // switching to it still gives its video the keyboard
        tabB->setFullscreen(false);
        tabB->setFullscreen(true);
        QTRY_COMPARE(QApplication::focusWidget(), static_cast<QWidget*>(tabB->view()));
    }

    void shutdown_with_floating_window_stops_session()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        AppRig rig(dir.path(), m_port);
        QVERIFY(rig.startAndDetect());
        AppController& c = *rig.controller;
        c.connectTo(kSerial, false);
        QPointer<SessionTab> tab(rig.sessionTab(1));
        QVERIFY(tab);
        QTRY_VERIFY2_WITH_TIMEOUT(tab->session()->state() == State::Streaming, qPrintable(rig.console()), 8000);
        QPointer<ScrcpySession> session(tab->session());
        child<QToolButton>(tab, "detachButton")->click();
        QPointer<FloatingSessionWindow> win(floatingOf(tab));
        QVERIFY(win);
        QCOMPARE(rig.tabs()->count(), 1);

        QSignalSpy done(&c, &AppController::shutdownFinished);
        QVERIFY(c.window()->close());
        QVERIFY(win.isNull() || !win->isVisible());   // closed at once, not re-docked
        QCOMPARE(rig.tabs()->count(), 1);
        QVERIFY(done.wait(4000));
        QCOMPARE(done.count(), 1);
        QVERIFY(!c.hasSession(kSerial));
        QTRY_VERIFY(win.isNull());
        QVERIFY(tab.isNull());
        QVERIFY(session.isNull());
        QCOMPARE(rig.tabs()->count(), 1);
        QVERIFY(!rig.console().contains(QStringLiteral("Reconnecting")));
    }

    void wireless_reconnect_and_retry_run_adb_connect_again()
    {
        const QString adbLog = m_dir.filePath(QStringLiteral("adb-%1.log").arg(m_counter));
        qputenv("FAKE_ADB_LOG", adbLog.toLocal8Bit());
        {   // the server dies: Reconnecting runs `adb connect` again before the next deploy
            qputenv("FAKE_SCRCPY_FLAGS", "--rate 10 --exit-after 20");
            QTemporaryDir dir;
            QVERIFY(dir.isValid());
            AppRig rig(dir.path(), m_port);
            QVERIFY(rig.startAndDetect());
            rig.controller->connectTo(kSerial, false);
            SessionTab* tab = rig.sessionTab(1);
            QVERIFY(tab);
            QTRY_VERIFY2_WITH_TIMEOUT(tab->session()->state() == State::Streaming, qPrintable(rig.console()), 8000);
            const int first = adbConnectCount(adbLog, kSerial);
            QCOMPARE(first, 1);   // open()
            QTRY_VERIFY2_WITH_TIMEOUT(tab->session()->state() == State::Reconnecting, qPrintable(rig.console()), 8000);
            QTRY_VERIFY_WITH_TIMEOUT(adbConnectCount(adbLog, kSerial) == first + 1, 3000);
            QTRY_COMPARE_WITH_TIMEOUT(rig.console().count(QStringLiteral("adb connect %1 → connected to").arg(kSerial)), 2, 3000);
            QTRY_VERIFY2_WITH_TIMEOUT(tab->session()->state() == State::Streaming, qPrintable(rig.console()), 8000);
            // Ordering: the reconnect's `adb connect` ran before the redeploy's push.
            const QStringList lines = adbLogLines(adbLog);
            QList<qsizetype> connects, pushes;
            for (qsizetype i = 0; i < lines.size(); ++i) {
                if (lines.at(i).trimmed() == QStringLiteral("connect ") + kSerial)
                    connects << i;
                else if (lines.at(i).contains(QStringLiteral(" push ")))
                    pushes << i;
            }
            QVERIFY2(connects.size() == 2 && pushes.size() >= 2, qPrintable(lines.join(QLatin1Char('\n'))));
            QVERIFY2(connects.at(1) < pushes.at(1), qPrintable(lines.join(QLatin1Char('\n'))));
            qunsetenv("FAKE_SCRCPY_FLAGS");
        }
        QFile::remove(adbLog);
        {   // a failed first deploy: the row is no longer "connected", the tab stays; Retry connects again
            qputenv("FAKE_ADB_SCENARIO", "pushfail");
            QTemporaryDir dir;
            QVERIFY(dir.isValid());
            AppRig rig(dir.path(), m_port);
            QVERIFY(rig.startAndDetect());
            rig.controller->connectTo(kSerial, false);
            SessionTab* tab = rig.sessionTab(1);
            QVERIFY(tab);
            QTRY_VERIFY_WITH_TIMEOUT(tab->session()->state() == State::Stopped, 5000);
            QTRY_VERIFY(rig.row(kSerial) && !rig.row(kSerial)->connected);
            QCOMPARE(rig.tabs()->count(), 2);
            QVERIFY(rig.controller->hasSession(kSerial));
            QCOMPARE(adbConnectCount(adbLog, kSerial), 1);

            QSignalSpy states(tab->session(), &ScrcpySession::stateChanged);
            child<QPushButton>(tab, "retryButton")->click();
            QCOMPARE(states.count(), 0);   // waits for its adb connect first
            QTRY_COMPARE_WITH_TIMEOUT(adbConnectCount(adbLog, kSerial), 2, 3000);
            QTRY_VERIFY_WITH_TIMEOUT(!states.isEmpty(), 3000);   // then started again
            QCOMPARE(states.first().first().value<State>(), State::Deploying);
            QTRY_VERIFY_WITH_TIMEOUT(tab->session()->state() == State::Stopped, 5000);
            QCOMPARE(rig.console().count(QStringLiteral("adb connect %1 → ").arg(kSerial)), 2);
        }
    }

    // Found in the bug sweep: Retry took the keyboard focus from the video; once the session
    // streamed again its overlay hid, Qt moved the focus on to the next widget of the window (out
    // of the tab), and what the user typed next went there instead of to the device.
    void retry_leaves_the_keyboard_with_the_video()
    {
        qputenv("FAKE_ADB_SCENARIO", "pushfail");
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        AppRig rig(dir.path(), m_port);
        QVERIFY(rig.startAndDetect());
        sp::ui::MainWindow* w = rig.controller->window();
        rig.controller->connectTo(kSerial, false);
        SessionTab* tab = rig.sessionTab(1);
        QVERIFY(tab);
        QTRY_VERIFY_WITH_TIMEOUT(tab->session()->state() == State::Stopped, 5000);
        w->activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(w));
        sp::ui::VideoView* view = tab->view();
        view->setFocus();
        QTRY_COMPARE(QApplication::focusWidget(), static_cast<QWidget*>(view));

        qputenv("FAKE_ADB_SCENARIO", "noreverse");   // the next deploy works
        auto* retry = child<QPushButton>(tab, "retryButton");
        QVERIFY(retry && retry->isVisible());
        QTest::mouseClick(retry, Qt::LeftButton);
        QTRY_VERIFY2_WITH_TIMEOUT(tab->session()->state() == State::Streaming, qPrintable(rig.console()), 8000);
        QVERIFY(!retry->isVisible());
        // The window's focus widget: the offscreen QPA activates the "Connected" Toast meanwhile.
        QCOMPARE(w->focusWidget(), static_cast<QWidget*>(view));
    }

    // A failed first deploy ends the connect-time recording; Retry must start it again, not refuse
    // it because the session is Stopped.
    void retry_after_failed_deploy_records_again()
    {
        qputenv("FAKE_ADB_SCENARIO", "pushfail");
        const auto unset = qScopeGuard([] { qunsetenv("FAKE_ADB_SCENARIO"); });
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        AppRig rig(dir.path(), m_port);
        AppController& c = *rig.controller;
        const QString target = dir.filePath(QStringLiteral("retry.mkv"));
        c.setRecordPathPicker([&](const QString&) { return target; });
        QVERIFY(rig.startAndDetect());
        sp::SessionOptions options = c.window()->sidebar()->options();
        options.recordEnabled = true;
        c.window()->sidebar()->setOptions(options);

        c.connectTo(kSerial, false);
        SessionTab* tab = rig.sessionTab(1);
        QVERIFY(tab);
        QTRY_VERIFY_WITH_TIMEOUT(tab->session()->state() == State::Stopped, 5000);

        QSignalSpy states(tab->session(), &ScrcpySession::stateChanged);
        child<QPushButton>(tab, "retryButton")->click();
        QTRY_VERIFY_WITH_TIMEOUT(!states.isEmpty(), 5000);   // after its adb connect
        QVERIFY2(!rig.console().contains(QStringLiteral("the session is not running")), qPrintable(rig.console()));
        QTRY_VERIFY_WITH_TIMEOUT(tab->session()->state() == State::Stopped, 5000);
        QVERIFY2(!rig.console().contains(QStringLiteral("the session is not running")), qPrintable(rig.console()));
    }

    // The user stopped the connect-time recording before the first deploy failed: Retry must not
    // start it again.
    void retry_after_a_user_stop_does_not_record()
    {
        qputenv("FAKE_ADB_SCENARIO", "pushfail");
        const auto unset = qScopeGuard([] { qunsetenv("FAKE_ADB_SCENARIO"); });
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        AppRig rig(dir.path(), m_port);
        AppController& c = *rig.controller;
        const QString target = dir.filePath(QStringLiteral("retry.mkv"));
        c.setRecordPathPicker([&](const QString&) { return target; });
        QVERIFY(rig.startAndDetect());
        sp::SessionOptions options = c.window()->sidebar()->options();
        options.recordEnabled = true;
        c.window()->sidebar()->setOptions(options);

        c.connectTo(kSerial, false);
        SessionTab* tab = rig.sessionTab(1);
        QVERIFY(tab);
        QTRY_VERIFY_WITH_TIMEOUT(tab->session()->state() == State::Stopped, 5000);
        emit tab->recordingStoppedByUser();   // what the Record button sends when it stops a recording

        QSignalSpy states(tab->session(), &ScrcpySession::stateChanged);
        QSignalSpy recording(tab->session(), &ScrcpySession::recordingChanged);
        child<QPushButton>(tab, "retryButton")->click();
        QTRY_VERIFY_WITH_TIMEOUT(!states.isEmpty(), 5000);
        QTRY_VERIFY_WITH_TIMEOUT(tab->session()->state() == State::Stopped, 5000);
        // startRecording() emits nothing; the session's end then reports the recording as stopped.
        QVERIFY2(recording.isEmpty(), "Retry started the recording the user had stopped");
    }

    // An external window for a device whose tab has ended says so, not "Already connected".
    void external_window_over_an_ended_tab_says_why()
    {
        qputenv("FAKE_ADB_SCENARIO", "pushfail");
        const auto unset = qScopeGuard([] { qunsetenv("FAKE_ADB_SCENARIO"); });
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        AppRig rig(dir.path(), m_port);
        AppController& c = *rig.controller;
        QVERIFY(rig.startAndDetect());
        c.connectTo(kSerial, false);
        SessionTab* tab = rig.sessionTab(1);
        QVERIFY(tab);
        QTRY_VERIFY_WITH_TIMEOUT(tab->session()->state() == State::Stopped, 5000);

        c.connectTo(kSerial, true);
        QVERIFY2(rig.console().contains(QStringLiteral("still has an ended in-app tab; close that tab first")),
                 qPrintable(rig.console()));
        QVERIFY(!rig.console().contains(QStringLiteral("Already connected")));
    }

    void native_recording_starts_with_the_mirror()
    {
        qputenv("FAKE_SCRCPY_FLAGS", "--rate 60");   // the whole fixture in ~1.4 s
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        AppRig rig(dir.path(), m_port);
        AppController& c = *rig.controller;
        c.settings()->recordDir = dir.path();
        const QString target = dir.filePath(QStringLiteral("native.mkv"));
        QString suggested;
        c.setRecordPathPicker([&](const QString& s) {
            suggested = s;
            return target;
        });
        QVERIFY(rig.startAndDetect());
        sp::SessionOptions options = c.window()->sidebar()->options();
        options.recordEnabled = true;
        c.window()->sidebar()->setOptions(options);

        c.connectTo(kSerial, false);
        // The same name as the tab's Record button suggests (the port kept, ':' -> '-').
        QVERIFY2(QFileInfo(suggested).fileName().startsWith(QStringLiteral("scrcpy-192.168.1.190-5555-")), qPrintable(suggested));
        QCOMPARE(QDir(QFileInfo(suggested).absolutePath()), QDir(dir.path()));
        QVERIFY(!rig.console().contains(QStringLiteral("isn't available in in-app tabs")));
        QVERIFY2(rig.console().contains(QStringLiteral("Recording → %1  (a new file after each reconnect)")
                                            .arg(QDir::toNativeSeparators(target))),
                 qPrintable(rig.console()));
        QCOMPARE(rig.tabs()->count(), 2);
        SessionTab* tab = rig.sessionTab(1);
        QVERIFY(tab);
        QTRY_VERIFY2_WITH_TIMEOUT(tab->session()->state() == State::Streaming, qPrintable(rig.console()), 8000);
        QVERIFY(tab->session()->isRecording());   // started before the session, while Idle
        QCOMPARE(tab->session()->recordingPath(), target);
        QTRY_VERIFY_WITH_TIMEOUT(child<QToolButton>(tab, "recordButton")->isChecked(), 3000);
        QVERIFY(QFile::exists(target));
        QTest::qWait(2500);   // the whole fixture has gone by

        // Cancelling the picker aborts the connect, as for an external window.
        c.disconnectSession(kSerial);
        QTRY_VERIFY_WITH_TIMEOUT(rig.tabs()->count() == 1, 4000);
        // From packet 0: every one of the fixture's 82 media packets, starting at its first key frame.
        QVERIFY2(rig.console().contains(QStringLiteral("recording saved → %1 (82 packets").arg(QDir::toNativeSeparators(target))),
                 qPrintable(rig.console()));
        bool firstIsKey = false;
        QCOMPARE(probePackets(target, &firstIsKey), 82);
        QVERIFY(firstIsKey);
        qunsetenv("FAKE_SCRCPY_FLAGS");
        c.setRecordPathPicker([](const QString&) { return QString(); });
        c.connectTo(kSerial, false);
        QCOMPARE(rig.tabs()->count(), 1);
        QVERIFY(rig.console().contains(QStringLiteral("Recording cancelled — connect aborted.")));
    }

    void record_toggle_starts_and_stops()
    {
        qputenv("FAKE_SCRCPY_FLAGS", "--rate 10");   // 8.5 s of fixture: the stream never idles here
        TabRig rig(quietOptions(), m_port);
        QTemporaryDir recs;
        QVERIFY(recs.isValid());
        rig.tab->setRecordDir(recs.path());
        QString suggested;
        QString pick = recs.filePath(QStringLiteral("missing/x.mp4"));   // first: a file that cannot be created
        rig.tab->setRecordPathPicker([&](const QString& s) {
            suggested = s;
            return pick;
        });
        QSignalSpy changed(rig.session.get(), &ScrcpySession::recordingChanged);
        QSignalSpy logSpy(rig.tab.get(), &SessionTab::log);
        rig.session->start();
        QVERIFY2(rig.streaming(), qPrintable(rig.trace()));

        auto* button = child<QToolButton>(rig.tab.get(), "recordButton");
        auto* label = child<QLabel>(rig.tab.get(), "recordLabel");
        QVERIFY(button && label);
        QVERIFY(button->isCheckable());
        QVERIFY(button->focusPolicy() == Qt::NoFocus);
        QCOMPARE(button->text(), QStringLiteral("Record"));
        QVERIFY(!button->isChecked());
        QVERIFY(!label->isVisible());

        // A failure: console ERROR + Toast, the button is not left on.
        button->click();
        QCOMPARE(QDir(QFileInfo(suggested).absolutePath()), QDir(recs.path()));
        QVERIFY2(QFileInfo(suggested).fileName().startsWith(QStringLiteral("scrcpy-192.168.1.190-5555-")), qPrintable(suggested));
        QVERIFY(suggested.endsWith(QStringLiteral(".mkv")));
        QTRY_VERIFY_WITH_TIMEOUT(!button->isChecked(), 3000);
        QVERIFY(!rig.session->isRecording());
        QVERIFY(std::any_of(logSpy.cbegin(), logSpy.cend(), [](const QList<QVariant>& args) {
            return args.at(0).toString().startsWith(QStringLiteral("ERROR: recording failed: "));
        }));
        QVERIFY(toastShown(QStringLiteral("Recording failed")));
        QCOMPARE(changed.count(), 1);   // (false, the failed file)

        // Start: the file opens at the next packet; the button and the label say so.
        pick = recs.filePath(QStringLiteral("tab.mkv"));
        button->click();
        QVERIFY(button->isChecked());
        QVERIFY(rig.session->isRecording());
        QTRY_COMPARE_WITH_TIMEOUT(changed.count(), 2, 3000);
        QCOMPARE(changed.last().at(0).toBool(), true);
        QCOMPARE(changed.last().at(1).toString(), pick);
        QCOMPARE(button->text(), QStringLiteral("\u23FA REC"));
        QVERIFY(label->isVisible());
        QCOMPARE(label->text(), QStringLiteral("REC tab.mkv"));
        QVERIFY2(rig.tab->statusText().endsWith(QStringLiteral(" · REC tab.mkv")), qPrintable(rig.tab->statusText()));

        QTest::qWait(2500);   // past config 13 + key 14: some frames in the file
        button->click();      // stop
        QVERIFY(!rig.session->isRecording());
        QVERIFY(!button->isChecked());
        QCOMPARE(button->text(), QStringLiteral("Record"));
        QVERIFY(!label->isVisible());
        QCOMPARE(changed.count(), 3);
        QCOMPARE(changed.last().at(0).toBool(), false);
        QVERIFY(QFileInfo(pick).size() > 0);
        QVERIFY2(rig.trace().contains(QStringLiteral("recording saved → %1 (").arg(QDir::toNativeSeparators(pick))),
                 qPrintable(rig.trace()));
        QCOMPARE(rig.tab->statusText(), QStringLiteral("connected → %1").arg(kSerial));

        // Cancelling the picker records nothing.
        rig.tab->setRecordPathPicker([](const QString&) { return QString(); });
        button->click();
        QVERIFY(!button->isChecked());
        QVERIFY(!rig.session->isRecording());
        QCOMPARE(changed.count(), 3);
    }

    void second_connect_same_serial_rejected()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        AppRig rig(dir.path(), m_port);
        QVERIFY(rig.startAndDetect());
        AppController& c = *rig.controller;
        QVERIFY(c.store()->devices().isEmpty());

        c.connectTo(kSerial, false);
        QCOMPARE(rig.tabs()->count(), 2);
        SessionTab* tab = rig.sessionTab(1);
        QVERIFY(tab);
        QTRY_VERIFY2_WITH_TIMEOUT(tab->session()->state() == State::Streaming, qPrintable(rig.console()), 8000);
        // Remembered once it streamed, like the external path (hw serial from Discovery).
        QTRY_VERIFY(c.store()->byEndpoint(kSerial).has_value());
        QCOMPARE(c.store()->byEndpoint(kSerial)->id, kPixelSerial);
        sp::DeviceStore saved(dir.filePath(QStringLiteral("devices.json")));
        QVERIFY(saved.load());
        QVERIFY(saved.byEndpoint(kSerial).has_value());

        c.connectTo(kSerial, false);
        QCOMPARE(rig.tabs()->count(), 2);
        QVERIFY2(rig.console().contains(QStringLiteral("Already connected to %1").arg(kSerial)), qPrintable(rig.console()));
        c.connectTo(kPixelSerial, false);   // the store id resolves to the same endpoint
        c.connectTo(kSerial, true);         // nor an external window on top of the tab
        QCOMPARE(rig.tabs()->count(), 2);
        QCOMPARE(rig.console().count(QStringLiteral("Already connected to %1").arg(kSerial)), 3);

        // The sidebar's "disconnect" action stops it like the tab's close button.
        emit c.window()->sidebar()->deviceAction(kPixelSerial, QStringLiteral("disconnect"));
        QTRY_VERIFY_WITH_TIMEOUT(rig.tabs()->count() == 1, 4000);
        QVERIFY(!c.hasSession(kSerial));
    }

    void av1_refused_in_tabs()
    {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        AppRig rig(dir.path(), m_port);
        AppController& c = *rig.controller;
        QVERIFY(rig.startAndDetect());
        sp::SessionOptions options = c.window()->sidebar()->options();
        options.codec = sp::SessionOptions::Codec::AV1;
        c.window()->sidebar()->setOptions(options);

        c.connectTo(kSerial, false);
        QCOMPARE(rig.tabs()->count(), 1);   // no tab, no session
        QVERIFY(!c.hasSession(kSerial));
        QCOMPARE(c.sessionCount(), 0);
        const QString text = QStringLiteral("AV1 is not supported in in-app tabs yet — pick H.264/H.265 or use an external window");
        QVERIFY2(rig.console().contains(QStringLiteral("ERROR: ") + text), qPrintable(rig.console()));
        QVERIFY(toastShown(text));
    }

    // One device on USB and Wi-Fi: a session keyed by the USB serial is found from the store id and from the
    // Wi-Fi endpoint once the device is online over Wi-Fi too (serialFor() then prefers Wi-Fi).
    void session_found_under_any_serial_of_the_device()
    {
        qputenv("FAKE_ADB_DEVICES", "usb");
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        AppRig rig(dir.path(), m_port);
        AppController& c = *rig.controller;
        sp::DeviceRecord r;
        r.id = kPixelSerial;
        r.usbSerial = kPixelSerial;
        r.endpoints = QStringList{kSerial};
        r.model = QStringLiteral("Pixel 8 Pro");
        c.store()->upsert(r);
        c.settings()->forceWirelessAdb = false;   // else the USB connect switches the device to Wi-Fi first
        c.window()->sidebar()->setForceWireless(false);
        QVERIFY(rig.startAndDetect());

        c.connectTo(kPixelSerial, false);   // online over USB only: keyed by the USB serial
        QCOMPARE(rig.tabs()->count(), 2);
        SessionTab* tab = rig.sessionTab(1);
        QVERIFY(tab);
        QTRY_VERIFY2_WITH_TIMEOUT(tab->session()->state() == State::Streaming, qPrintable(rig.console()), 8000);
        QVERIFY(c.hasSession(kPixelSerial));

        qputenv("FAKE_ADB_DEVICES", "both");
        QSignalSpy detected(&c, &AppController::detectFinished);
        c.detect();
        QVERIFY(detected.wait(10000));

        c.connectTo(kPixelSerial, false);   // now resolves to the Wi-Fi endpoint: still the same device
        c.connectTo(kSerial, false);
        c.connectTo(kSerial, true);
        QCOMPARE(rig.tabs()->count(), 2);
        QCOMPARE(c.sessionCount(), 1);
        QCOMPARE(rig.console().count(QStringLiteral("Already connected to %1").arg(kPixelSerial)), 3);

        c.disconnectSession(kSerial);   // the Wi-Fi endpoint finds the USB session
        QTRY_VERIFY_WITH_TIMEOUT(rig.tabs()->count() == 1, 4000);
        QVERIFY(!c.hasSession(kPixelSerial));
        QCOMPARE(c.sessionCount(), 0);

        // The same through the store id (the sidebar's "disconnect" action).
        c.connectTo(kPixelSerial, false);   // over Wi-Fi this time
        QCOMPARE(rig.tabs()->count(), 2);
        QTRY_VERIFY2_WITH_TIMEOUT(rig.sessionTab(1)->session()->state() == State::Streaming, qPrintable(rig.console()), 8000);
        QVERIFY(c.hasSession(kSerial));
        emit c.window()->sidebar()->deviceAction(kPixelSerial, QStringLiteral("disconnect"));
        QTRY_VERIFY_WITH_TIMEOUT(rig.tabs()->count() == 1, 4000);
        QCOMPARE(c.sessionCount(), 0);
    }

    // The device menu's "switch to Wi-Fi" runs the same steps as Force Wireless, without a tab.
    void menu_switch_to_wifi_connects_the_endpoint()
    {
        const QString adbLog = m_dir.filePath(QStringLiteral("adb-%1.log").arg(m_counter));
        qputenv("FAKE_ADB_LOG", adbLog.toLocal8Bit());
        qputenv("FAKE_ADB_SCENARIO", "noreverse,usb");
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        AppRig rig(dir.path(), m_port);
        AppController& c = *rig.controller;
        QVERIFY(rig.startAndDetect());
        QVERIFY(QFile::remove(adbLog));

        emit c.window()->sidebar()->deviceAction(kPixelSerial, QStringLiteral("tcpip"));
        QTRY_VERIFY2_WITH_TIMEOUT(rig.console().contains(QStringLiteral("%1 is now reachable as %2.").arg(kPixelSerial, kSerial)),
                                  qPrintable(rig.console()), 15000);
        QCOMPARE(rig.tabs()->count(), 1);   // no session
        const QStringList lines = adbLogLines(adbLog);
        const QString usb = QStringLiteral("-s %1 ").arg(kPixelSerial);
        const qsizetype addr = lines.indexOf(usb + QStringLiteral("shell ip -f inet addr show wlan0"));
        const qsizetype tcpip = lines.indexOf(usb + QStringLiteral("tcpip 5555"));
        const qsizetype connect = lines.indexOf(QStringLiteral("connect ") + kSerial);
        QVERIFY2(addr >= 0 && tcpip > addr && connect > tcpip, qPrintable(lines.join(QLatin1Char(10))));
    }

    // Force Wireless (on by default) and a device online over USB only: read its Wi-Fi address,
    // `adb tcpip 5555`, `adb connect <ip>:5555`, then the tab mirrors over Wi-Fi and the device's
    // record gains the endpoint.
    void usb_with_force_wireless_switches_to_wifi()
    {
        const QString adbLog = m_dir.filePath(QStringLiteral("adb-%1.log").arg(m_counter));
        qputenv("FAKE_ADB_LOG", adbLog.toLocal8Bit());
        qputenv("FAKE_ADB_SCENARIO", "noreverse,usb");
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        AppRig rig(dir.path(), m_port);
        AppController& c = *rig.controller;
        QVERIFY(c.settings()->forceWirelessAdb);   // the default
        QVERIFY(c.window()->sidebar()->forceWireless());
        QVERIFY(rig.startAndDetect());
        QVERIFY(c.store()->devices().isEmpty());
        QVERIFY(QFile::remove(adbLog));   // only the connect's commands from here on

        c.connectTo(kPixelSerial, false);
        QCOMPARE(rig.tabs()->count(), 1);   // no tab while it switches
        c.connectTo(kPixelSerial, false);   // a second click meanwhile starts no second switch
        QVERIFY2(rig.console().contains(QStringLiteral("Force Wireless: %1 is already switching to Wi-Fi.").arg(kPixelSerial)),
                 qPrintable(rig.console()));
        QTRY_COMPARE_WITH_TIMEOUT(rig.tabs()->count(), 2, 15000);
        SessionTab* tab = rig.sessionTab(1);
        QVERIFY(tab);
        QCOMPARE(tab->session()->serial(), kSerial);
        QVERIFY(c.hasSession(kSerial));
        QVERIFY(!c.hasSession(kPixelSerial));
        QTRY_VERIFY2_WITH_TIMEOUT(tab->session()->state() == State::Streaming, qPrintable(rig.console()), 8000);

        const QStringList lines = adbLogLines(adbLog);
        const QString usb = QStringLiteral("-s %1 ").arg(kPixelSerial);
        const qsizetype addr = lines.indexOf(usb + QStringLiteral("shell ip -f inet addr show wlan0"));
        const qsizetype tcpip = lines.indexOf(usb + QStringLiteral("tcpip 5555"));
        const qsizetype connect = lines.indexOf(QStringLiteral("connect ") + kSerial);
        QVERIFY2(addr >= 0 && tcpip > addr && connect > tcpip, qPrintable(lines.join(QLatin1Char('\n'))));
        QCOMPARE(lines.count(usb + QStringLiteral("tcpip 5555")), 1);
        QVERIFY(!lines.contains(usb + QStringLiteral("shell ip route")));   // wlan0 answered
        // The session itself deploys over Wi-Fi.
        const QString pushOverWifi = QStringLiteral("-s %1 push ").arg(kSerial);
        QVERIFY2(std::any_of(lines.cbegin() + connect, lines.cend(),
                             [&](const QString& l) { return l.startsWith(pushOverWifi); }),
                 qPrintable(lines.join(QLatin1Char('\n'))));

        const QString console = rig.console();
        const QStringList steps{
            QStringLiteral("Force Wireless: adb -s %1 shell ip -f inet addr show wlan0 → 192.168.1.190").arg(kPixelSerial),
            QStringLiteral("Force Wireless: adb -s %1 tcpip 5555 → restarting in TCP mode port: 5555").arg(kPixelSerial),
            QStringLiteral("Force Wireless: adb connect %1 → connected to %1").arg(kSerial)};
        for (const QString& step : steps)
            QVERIFY2(console.contains(step), qPrintable(step + QStringLiteral("\n---\n") + console));
        QVERIFY2(!console.contains(QStringLiteral("WARNING")), qPrintable(console));

        // The device (hw serial = the USB serial) is remembered with its new endpoint.
        const std::optional<sp::DeviceRecord> r = c.store()->byEndpoint(kSerial);
        QVERIFY(r.has_value());
        QCOMPARE(r->id, kPixelSerial);
        QCOMPARE(r->usbSerial, kPixelSerial);
        QCOMPARE(c.store()->devices().size(), 1);
        sp::DeviceStore saved(dir.filePath(QStringLiteral("devices.json")));
        QVERIFY(saved.load());
        QVERIFY(saved.byEndpoint(kSerial).has_value());
        QTRY_VERIFY(rig.row(kPixelSerial) && rig.row(kPixelSerial)->connected);

        c.connectTo(kPixelSerial, false);   // the USB serial finds the Wi-Fi session
        QCOMPARE(rig.tabs()->count(), 2);
        QVERIFY2(rig.console().contains(QStringLiteral("Already connected to %1").arg(kSerial)), qPrintable(rig.console()));
        QCOMPARE(adbLogLines(adbLog).count(usb + QStringLiteral("tcpip 5555")), 1);
    }

    // An mDNS serial (adb's auto-connect over Wi-Fi) is no USB device: Force Wireless leaves it
    // alone instead of `adb tcpip`, which would restart its adbd and drop the connection.
    void force_wireless_skips_an_mdns_serial()
    {
        const QString mdns = QStringLiteral("adb-2B141FDH2004G3-AbCdEf._adb-tls-connect._tcp");
        const QString adbLog = m_dir.filePath(QStringLiteral("adb-%1.log").arg(m_counter));
        qputenv("FAKE_ADB_LOG", adbLog.toLocal8Bit());
        sp::AdbClient adb(QStringLiteral(TESTS_PYTHON), {kFakeAdb});
        sp::Settings settings(m_dir.filePath(QStringLiteral("mdns-settings-%1.json").arg(m_counter)));
        sp::ui::Fonts fonts;
        sp::ui::MainWindow window(&settings, &fonts);
        sp::ui::NativeSessionManager native(&window, &fonts);
        QStringList endpoints;
        int calls = 0;
        native.switchToWireless(&adb, mdns, QColor(Qt::red), [&](const QString& endpoint) {
            ++calls;
            endpoints << endpoint;
        });
        QTRY_COMPARE_WITH_TIMEOUT(calls, 1, 3000);
        QCOMPARE(endpoints, QStringList{QString()});   // mirror on the serial as it is
        QTest::qWait(200);
        QVERIFY(!native.isSwitching(mdns));
        const QString adbCalls = adbLogLines(adbLog).join(QLatin1Char('\n'));
        QVERIFY2(!adbCalls.contains(QStringLiteral("tcpip")), qPrintable(adbCalls));

        // The external window: --serial without --tcpip.
        QString log;
        sp::ui::ExternalSessionManager external([] {
            return sp::ui::ExternalSessionManager::Environment{nullptr, QStringLiteral(TESTS_PYTHON), {}, true};
        });
        external.setPrefixArgs({QStringLiteral(TESTS_DIR "/fake_scrcpy_bin.py")});
        QObject::connect(&external, &sp::ui::ExternalSessionManager::log, &external,
                         [&](const QString& line) { log += line + QLatin1Char('\n'); });
        external.add(mdns, quietOptions(), {}, QColor(Qt::red));
        external.launch(mdns);
        QTRY_VERIFY2_WITH_TIMEOUT(log.contains(QStringLiteral("INFO: args: ")), qPrintable(log), 8000);
        QVERIFY2(log.contains(QStringLiteral("$ scrcpy --serial ") + mdns), qPrintable(log));
        QVERIFY2(!log.contains(QStringLiteral("--tcpip")), qPrintable(log));
        external.stopAll();
        QTRY_VERIFY_WITH_TIMEOUT(!external.has(mdns), 5000);
    }

    // No Wi-Fi address (no wlan0, no wlan route): no `adb tcpip` (adbd is not restarted for nothing),
    // a WARNING, and the tab mirrors over USB.
    void force_wireless_falls_back_to_usb_when_no_ip()
    {
        const QString adbLog = m_dir.filePath(QStringLiteral("adb-%1.log").arg(m_counter));
        qputenv("FAKE_ADB_LOG", adbLog.toLocal8Bit());
        qputenv("FAKE_ADB_SCENARIO", "noreverse,usb,nowlan");
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        AppRig rig(dir.path(), m_port);
        AppController& c = *rig.controller;
        QVERIFY(rig.startAndDetect());

        c.connectTo(kPixelSerial, false);
        QTRY_COMPARE_WITH_TIMEOUT(rig.tabs()->count(), 2, 8000);
        SessionTab* tab = rig.sessionTab(1);
        QVERIFY(tab);
        QCOMPARE(tab->session()->serial(), kPixelSerial);
        QTRY_VERIFY2_WITH_TIMEOUT(tab->session()->state() == State::Streaming, qPrintable(rig.console()), 8000);

        const QStringList lines = adbLogLines(adbLog);
        const QString usb = QStringLiteral("-s %1 ").arg(kPixelSerial);
        QVERIFY(lines.contains(usb + QStringLiteral("shell ip -f inet addr show wlan0")));
        QVERIFY(lines.contains(usb + QStringLiteral("shell ip route")));   // the fallback
        QVERIFY2(!lines.contains(usb + QStringLiteral("tcpip 5555")), qPrintable(lines.join(QLatin1Char('\n'))));
        const QString console = rig.console();
        QVERIFY2(console.contains(QStringLiteral("WARNING: Force Wireless: reading the Wi-Fi address failed — mirroring over USB")),
                 qPrintable(console));
        QVERIFY(!c.store()->byEndpoint(kSerial).has_value());
        QTRY_VERIFY(c.store()->byId(kPixelSerial).has_value());   // remembered once it streamed, as a USB device
    }

    // `adb tcpip` worked but `adb connect` keeps failing: a WARNING and the tab mirrors over USB.
    void force_wireless_falls_back_to_usb_when_connect_fails()
    {
        const QString adbLog = m_dir.filePath(QStringLiteral("adb-%1.log").arg(m_counter));
        qputenv("FAKE_ADB_LOG", adbLog.toLocal8Bit());
        qputenv("FAKE_ADB_SCENARIO", "noreverse,usb,connectfail");
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        AppRig rig(dir.path(), m_port);
        AppController& c = *rig.controller;
        QVERIFY(rig.startAndDetect());

        c.connectTo(kPixelSerial, false);
        QTRY_COMPARE_WITH_TIMEOUT(rig.tabs()->count(), 2, 15000);
        SessionTab* tab = rig.sessionTab(1);
        QVERIFY(tab);
        QCOMPARE(tab->session()->serial(), kPixelSerial);
        QTRY_VERIFY2_WITH_TIMEOUT(tab->session()->state() == State::Streaming, qPrintable(rig.console()), 8000);
        QVERIFY(adbLogLines(adbLog).contains(QStringLiteral("-s %1 tcpip 5555").arg(kPixelSerial)));
        QVERIFY(adbConnectCount(adbLog, kSerial) >= 1);
        const QString console = rig.console();
        QVERIFY2(console.contains(QStringLiteral("WARNING: Force Wireless: adb connect %1 failed — mirroring over USB").arg(kSerial)),
                 qPrintable(console));
        QVERIFY(!c.store()->byEndpoint(kSerial).has_value());
    }

    // Force Wireless off: the USB serial at once, no Wi-Fi commands.
    void force_wireless_off_uses_usb()
    {
        const QString adbLog = m_dir.filePath(QStringLiteral("adb-%1.log").arg(m_counter));
        qputenv("FAKE_ADB_LOG", adbLog.toLocal8Bit());
        qputenv("FAKE_ADB_SCENARIO", "noreverse,usb");
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        AppRig rig(dir.path(), m_port);
        AppController& c = *rig.controller;
        QVERIFY(rig.startAndDetect());
        child<QCheckBox>(c.window()->sidebar(), "forceWireless")->click();   // the user unticks it
        QVERIFY(!c.settings()->forceWirelessAdb);

        c.connectTo(kPixelSerial, false);
        QCOMPARE(rig.tabs()->count(), 2);   // at once, like any USB connect
        SessionTab* tab = rig.sessionTab(1);
        QVERIFY(tab);
        QCOMPARE(tab->session()->serial(), kPixelSerial);
        QTRY_VERIFY2_WITH_TIMEOUT(tab->session()->state() == State::Streaming, qPrintable(rig.console()), 8000);
        const QStringList lines = adbLogLines(adbLog);
        for (const QString& l : lines)
            QVERIFY2(!l.contains(QStringLiteral("tcpip")) && !l.contains(QStringLiteral(" ip "))
                         && !l.startsWith(QStringLiteral("connect ")),
                     qPrintable(lines.join(QLatin1Char('\n'))));
        QVERIFY(!rig.console().contains(QStringLiteral("Force Wireless")));
    }

    // ── dual pane ───────────────────────────────────────────────────────────
    void dual_pane_shows_two_phones_in_one_tab()
    {
        qputenv("FAKE_ADB_DEVICES", "two");
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        DualRig rig(dir.path());
        QVERIFY(rig.startAndDetect());
        AppController& c = *rig.controller;
        sp::ui::MainWindow* w = c.window();
        const QString dumpA = m_dir.filePath(QStringLiteral("dual-a-%1.bin").arg(m_counter));
        const QString dumpB = m_dir.filePath(QStringLiteral("dual-b-%1.bin").arg(m_counter));
        QVERIFY2(rig.connectPhone(kSerial, dumpA), qPrintable(rig.console()));
        QCOMPARE(rig.tabs()->count(), 2);

        // The popup: both phones listed, the second one not mirrored yet; Apply connects it.
        child<QPushButton>(w->sidebar(), "layoutButton")->click();
        auto* dialog = w->findChild<sp::ui::LayoutDialog*>();
        QVERIFY(dialog);
        QVERIFY(!dialog->dualPane());
        child<QWidget>(dialog, "dualPane")->setFocus();
        QTest::keyClick(child<QWidget>(dialog, "dualPane"), Qt::Key_Space);
        QVERIFY(dialog->dualPane());
        rig.nextServer(dumpB);
        child<QPushButton>(dialog, "primary")->click();
        QVERIFY(c.settings()->dualPane);
        QVERIFY2(rig.streaming(kSecondEndpoint), qPrintable(rig.console()));

        QCOMPARE(rig.tabs()->count(), 2);
        QCOMPARE(rig.tabs()->tabText(1), QStringLiteral("Pixel 8 Pro / Pixel 7"));
        QCOMPARE(rig.tabs()->currentIndex(), 1);
        DualSessionPage* page = rig.page();
        QVERIFY(page);
        SessionTab* a = page->left();
        SessionTab* b = page->right();
        QCOMPARE(a->session()->serial(), kSerial);
        QCOMPARE(b->session()->serial(), kSecondEndpoint);
        QTRY_COMPARE(c.settings()->dualRightId, kSecondSerial);   // its id since it is remembered

        // [buttons | video][video | buttons], the videos touching, equal halves.
        const auto x = [page](QWidget* child, int at) { return child->mapTo(page, QPoint(at, 0)).x(); };
        QTRY_VERIFY(std::abs(a->width() - b->width()) <= 1);
        auto* barA = child<QWidget>(a, "sessionToolbar");
        auto* barB = child<QWidget>(b, "sessionToolbar");
        QCOMPARE(x(barA, 0), 0);
        QCOMPARE(x(barB, barB->width()), page->width());
        // The fixture is portrait, landscape, then portrait again: wait for the last part (its key
        // frame's pts), because the first one can turn landscape between the checks below.
        constexpr qint64 kLastRotationPtsUs = 1344041954543;
        const auto settled = [](SessionTab* t) { return t->view()->lastFrame().ptsUs >= kLastRotationPtsUs; };
        QTRY_VERIFY_WITH_TIMEOUT(settled(a) && settled(b), 15000);
        QCOMPARE(a->view()->presentedFrameSize(), QSize(216, 480));
        QCOMPARE(b->view()->presentedFrameSize(), QSize(216, 480));
        const QRect videoA = a->view()->displayedVideoRect();
        const QRect videoB = b->view()->displayedVideoRect();
        QVERIFY(videoA.width() < a->view()->width());   // there are bars, all on the outer side
        QVERIFY(std::abs(x(a->view(), videoA.right() + 1) - x(b->view(), videoB.left())) <= 1);

        // Each phone gets its own input only.
        child<QToolButton>(b, "homeButton")->click();
        const QByteArray home = sp::proto::injectKeycode(sp::proto::KeyAction::Down, sp::proto::akey::Home, 0, 0)
                                + sp::proto::injectKeycode(sp::proto::KeyAction::Up, sp::proto::akey::Home, 0, 0);
        QTRY_COMPARE_WITH_TIMEOUT(readBytes(dumpB), home, 3000);
        QCOMPARE(readBytes(dumpA), QByteArray());
        QTest::mouseClick(a->view(), Qt::LeftButton, {}, videoA.center());
        QTRY_COMPARE_WITH_TIMEOUT(readBytes(dumpA).size(), 64, 3000);
        const QByteArray touch = readBytes(dumpA);
        QVERIFY(std::abs(qFromBigEndian<qint32>(touch.constData() + 10) - a->view()->presentedFrameSize().width() / 2) <= 2);
        QCOMPARE(readBytes(dumpB), home);

        // The status bar follows the phone with the keyboard.
        w->activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(w));
        auto* status = child<QLabel>(w, "statusBarLabel");
        b->view()->setFocus();
        QTRY_COMPARE(status->text(), b->statusText());
        a->view()->setFocus();
        QTRY_COMPARE(status->text(), a->statusText());

        // Full screen: both phones, no columns, the keyboard stays where it was.
        w->setFullscreenMode(true);
        QVERIFY(a->isFullscreen() && b->isFullscreen());
        QVERIFY(a->view()->isVisible() && b->view()->isVisible());
        QVERIFY(!barA->isVisible() && !barB->isVisible());
        QCOMPARE(page->activeTab(), a);
        QCOMPARE(QApplication::focusWidget(), static_cast<QWidget*>(a->view()));
        w->setFullscreenMode(false);
        QVERIFY(barA->isVisible() && barB->isVisible());

        // × closes both.
        emit rig.tabs()->tabCloseRequested(1);
        QTRY_COMPARE_WITH_TIMEOUT(rig.tabs()->count(), 1, 5000);
        QCOMPARE(c.sessionCount(), 0);
        QVERIFY(!rig.console().contains(QStringLiteral("Reconnecting")));
    }

    void dual_pane_splits_and_forms_again()
    {
        qputenv("FAKE_ADB_DEVICES", "two");
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        DualRig rig(dir.path());
        QVERIFY(rig.startAndDetect());
        AppController& c = *rig.controller;
        const QString third = QStringLiteral("10.0.0.3:5555");
        QVERIFY2(rig.connectPhone(kSerial), qPrintable(rig.console()));
        QVERIFY2(rig.connectPhone(third), qPrintable(rig.console()));
        QVERIFY2(rig.connectPhone(kSecondEndpoint), qPrintable(rig.console()));
        QPointer<SessionTab> a(rig.tabOf(kSerial));
        QPointer<SessionTab> b(rig.tabOf(kSecondEndpoint));
        SessionTab* other = rig.tabOf(third);
        QCOMPARE(rig.tabs()->count(), 4);

        rig.tabs()->setCurrentIndex(0);
        c.applyLayout(true, kSecondSerial, kPixelSerial);
        QCOMPARE(rig.tabs()->count(), 3);   // the third phone keeps its tab
        QVERIFY(rig.page());
        QCOMPARE(rig.page()->left(), b.data());
        QCOMPARE(rig.tabs()->currentWidget(), static_cast<QWidget*>(rig.page()));
        QCOMPARE(rig.tabs()->widget(1), static_cast<QWidget*>(rig.page()));
        QCOMPARE(rig.tabs()->widget(2), static_cast<QWidget*>(other));
        QCOMPARE(rig.tabs()->tabText(1), QStringLiteral("Pixel 7 / Pixel 8 Pro"));

        // Detach one: the other stays on screen as a single tab; Dock pairs them up again.
        child<QToolButton>(a, "detachButton")->click();
        QVERIFY(floatingOf(a));
        QVERIFY(!rig.page());
        QCOMPARE(a->pane(), SessionTab::Pane::Single);
        QCOMPARE(b->pane(), SessionTab::Pane::Single);
        QCOMPARE(rig.tabs()->count(), 3);
        QCOMPARE(rig.tabs()->currentWidget(), static_cast<QWidget*>(b));
        QCOMPARE(rig.tabs()->tabText(rig.tabs()->currentIndex()), QStringLiteral("Pixel 7"));
        child<QToolButton>(a, "detachButton")->click();
        QVERIFY(rig.page());
        QCOMPARE(rig.page()->left(), b.data());
        QCOMPARE(rig.page()->right(), a.data());
        QVERIFY(a->isVisible() && b->isVisible());

        // Double-click detaches the active phone.
        rig.page()->setActiveTab(b);
        emit c.window()->detachRequested(1);
        QVERIFY(floatingOf(b));
        QCOMPARE(rig.tabs()->currentWidget(), static_cast<QWidget*>(a));
        c.applyLayout(true, kSecondSerial, kPixelSerial);   // Apply brings a detached phone back in
        QVERIFY(rig.page() && rig.page()->contains(b));

        // Single pane and back.
        c.applyLayout(false, {}, {});
        QVERIFY(!rig.page());
        QCOMPARE(rig.tabs()->count(), 4);
        QCOMPARE(c.settings()->dualLeftId, kSecondSerial);   // remembered for the next time
        c.applyLayout(true, kPixelSerial, kSecondSerial);
        QCOMPARE(rig.page()->left(), a.data());

        // One phone ends: the other goes on in a tab of its own, still streaming.
        c.disconnectSession(kSerial);
        QTRY_VERIFY_WITH_TIMEOUT(a.isNull(), 5000);
        QVERIFY(!rig.page());
        QCOMPARE(rig.tabs()->count(), 3);
        QCOMPARE(rig.tabs()->currentWidget(), static_cast<QWidget*>(b));
        QCOMPARE(b->session()->state(), State::Streaming);
        const qint64 pts = b->view()->lastFrame().ptsUs;
        QTRY_VERIFY_WITH_TIMEOUT(b->view()->lastFrame().ptsUs != pts, 3000);
        // Connected again: side by side again.
        QVERIFY2(rig.connectPhone(kSerial), qPrintable(rig.console()));
        QVERIFY(rig.page());
        QCOMPARE(rig.page()->left(), rig.tabOf(kSerial));
        QCOMPARE(rig.page()->right(), b.data());

        // Quit while paired.
        QSignalSpy done(&c, &AppController::shutdownFinished);
        QVERIFY(c.window()->close());
        QVERIFY(done.wait(6000));
        QCOMPARE(c.sessionCount(), 0);
    }

    // Both phones end in an error: their panes stay, each with its Retry; and the controller may go
    // away while they are paired.
    void dual_pane_keeps_failed_phones()
    {
        qputenv("FAKE_ADB_SCENARIO", "noreverse,pushfail");
        qputenv("FAKE_ADB_DEVICES", "two");
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        DualRig rig(dir.path());
        QVERIFY(rig.startAndDetect());
        rig.nextServer();
        rig.controller->applyLayout(true, kSerial, kSecondEndpoint);
        DualSessionPage* page = rig.page();
        QVERIFY(page);
        QTRY_VERIFY_WITH_TIMEOUT(page->left()->session()->state() == State::Stopped, 5000);
        QTRY_VERIFY_WITH_TIMEOUT(page->right()->session()->state() == State::Stopped, 5000);
        QCOMPARE(rig.page(), page);
        QVERIFY(child<QPushButton>(page->left(), "retryButton")->isVisible());
        QVERIFY(child<QPushButton>(page->right(), "retryButton")->isVisible());
        child<QPushButton>(page->left(), "overlayCloseButton")->click();
        QTRY_VERIFY(!rig.page());
        QCOMPARE(rig.tabs()->count(), 2);
        rig.controller->applyLayout(true, kSerial, kSecondEndpoint);
        QVERIFY(rig.page());
    }

    // The status bar, full screen and a double-click on the tab all act on the active phone: it must
    // be the one with the keyboard, also after a Retry of the other one.
    void dual_pane_focus_follows_retry_and_stays_in_the_sidebar()
    {
        qputenv("FAKE_ADB_SCENARIO", "noreverse,pushfail");
        qputenv("FAKE_ADB_DEVICES", "two");
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        DualRig rig(dir.path());
        QVERIFY(rig.startAndDetect());
        sp::ui::MainWindow* w = rig.controller->window();
        rig.nextServer();
        rig.controller->applyLayout(true, kSerial, kSecondEndpoint);
        QPointer<DualSessionPage> page = rig.page();
        QVERIFY(page);
        SessionTab* a = page->left();
        SessionTab* b = page->right();
        QTRY_VERIFY_WITH_TIMEOUT(a->session()->state() == State::Stopped, 5000);
        QTRY_VERIFY_WITH_TIMEOUT(b->session()->state() == State::Stopped, 5000);
        w->activateWindow();
        QVERIFY(QTest::qWaitForWindowActive(w));
        a->view()->setFocus();
        QTRY_COMPARE(page->activeTab(), a);
        child<QPushButton>(b, "retryButton")->click();
        QCOMPARE(page->activeTab(), b);
        QCOMPARE(w->focusWidget(), static_cast<QWidget*>(b->view()));
        QTest::qWait(50);
        QTRY_VERIFY_WITH_TIMEOUT(b->session()->state() == State::Stopped, 5000);

        // One phone ends while the user types in the sidebar: the rest of the text must not go to
        // the other phone.
        auto* ip = child<QLineEdit>(w->sidebar(), "ipEdit");
        ip->setFocus();
        rig.controller->disconnectSession(kSerial);
        QTRY_VERIFY(!page);
        QCOMPARE(rig.tabs()->count(), 2);
        QCOMPARE(w->focusWidget(), static_cast<QWidget*>(ip));
    }

    // The pair is saved as "ep:" ids (phones known by address only) and Detect merges the records
    // into the hardware serials': the same phones, and the saved ids follow.
    void dual_pane_follows_merged_records()
    {
        qputenv("FAKE_ADB_SCENARIO", "noreverse,pushfail");
        qputenv("FAKE_ADB_DEVICES", "two");
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        DualRig rig(dir.path());
        QVERIFY(rig.startAndDetect());
        rig.nextServer();
        AppController& c = *rig.controller;
        c.store()->remember(kSerial, kPixelSerial, QStringLiteral("Pixel 8 Pro"));
        c.store()->remember(kSecondEndpoint, kSecondSerial, QStringLiteral("Pixel 7"));
        c.applyLayout(true, QStringLiteral("ep:") + kSerial, QStringLiteral("ep:") + kSecondEndpoint);
        QVERIFY2(rig.page(), qPrintable(rig.console()));
        QCOMPARE(rig.page()->left()->session()->serial(), kSerial);
        QCOMPARE(rig.page()->right()->session()->serial(), kSecondEndpoint);
        QCOMPARE(c.settings()->dualLeftId, kPixelSerial);
        QCOMPARE(c.settings()->dualRightId, kSecondSerial);
    }
};

QTEST_MAIN(SessionTabTest)
#include "session_tab_test.moc"
