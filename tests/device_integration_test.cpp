// Device integration test: one real ScrcpySession against a phone over Wi-Fi with the bundled adb
// and the stock scrcpy-server 3.3.4. Skipped unless SCRCPY_PRO_DEVICE=<ip:port> is set, so the
// suite stays green on machines without a phone:
//
//   $env:SCRCPY_PRO_DEVICE='192.168.1.190:5555'; pwsh ./build.ps1 -TestFilter device_integration
//
// The cases share one session and run in order (streams_live starts it, stop_is_clean stops it);
// a failing case stops the session so the later ones skip instead of piling up timeouts. The phone
// sees the server running and one Back key press; nothing else is sent to it.

#include "sp/IVideoSurface.h"
#include "sp/SessionOptions.h"
#include "sp/VideoFrame.h"
#include "sp/adb/AdbClient.h"
#include "sp/protocol/Constants.h"
#include "sp/protocol/ControlMessage.h"
#include "sp/session/ScrcpySession.h"
#include "sp/session/ServerDeployer.h"
#include "sp/video/Recorder.h"

#include <QDeadlineTimer>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QRegularExpression>
#include <QSet>
#include <QtTest>

#include <algorithm>
#include <memory>

using namespace sp;
using State = ScrcpySession::State;

// QSKIP returns from the enclosing function, so this has to be a macro, not a helper.
#define REQUIRE_STREAMING()                                                  \
    do {                                                                     \
        if (!streaming())                                                    \
            QSKIP("no live session (streams_live failed or did not run)");   \
    } while (false)

namespace {

constexpr int kConnectTimeoutMs = 10000;   // adb connect
constexpr int kAdbTimeoutMs = 5000;        // every other adb command of the test
constexpr int kStreamingTimeoutMs = 15000;
constexpr int kFrameWindowMs = 5000;
// Frames presented in the kFrameWindowMs after Streaming. Android's encoder input only produces
// frames when the screen content changes, plus a burst of repeats of the last frame (scrcpy sets
// KEY_REPEAT_PREVIOUS_FRAME_AFTER = 100 ms; AOSP GraphicBufferSource repeats at most 10 times), so
// a static screen (lock screen, idle home) yields about 10 frames and then nothing: measured on the
// Pixel 8 Pro as 8.1 fps -> 3.0 fps -> 0 fps with 0.00 Mbps on the socket. The default threshold is
// therefore that burst; with something moving on the phone (a video, an animation) run with
// SCRCPY_PRO_DEVICE_MIN_FRAMES=60 to assert real throughput.
constexpr int kDefaultMinFrames = 5;
constexpr int kQuietMs = 1000;          // key_frame_request: no frame for this long = static screen
constexpr int kQuietTimeoutMs = 8000;
constexpr int kNoErrorWindowMs = 1000;
constexpr int kKeyFrameTimeoutMs = 2000;
constexpr int kStopTimeoutMs = 3000;

// A file below the SDK downloads (SP_THIRD_PARTY_DIR: <repo>/third_party or $SCRCPY_PRO_THIRD_PARTY).
QString thirdPartyPath(const char* relative)
{
    return QFileInfo(QStringLiteral(SP_THIRD_PARTY_DIR "/") + QLatin1String(relative)).absoluteFilePath();
}

QString adbProgram()
{
#ifdef Q_OS_WIN
    const QString bundled = thirdPartyPath("platform-tools-windows/adb.exe");
#else
    const QString bundled = thirdPartyPath("platform-tools-linux/adb");
#endif
    return QFileInfo::exists(bundled) ? bundled : AdbClient::locateBundledAdb();
}

// Test double for the video view: counts and remembers what was presented.
class CountingSurface : public IVideoSurface
{
public:
    void present(const VideoFrame& frame) override
    {
        ++presented;
        m_last = frame.size();
    }
    QSize presentedFrameSize() const override { return m_last; }
    QRect displayedVideoRect() const override { return QRect(QPoint(0, 0), m_last); }

    int presented = 0;

private:
    QSize m_last{0, 0};
};

} // namespace

class DeviceIntegrationTest : public QObject
{
    Q_OBJECT

    QString m_serial;
    std::unique_ptr<AdbClient> m_adb;
    std::unique_ptr<ScrcpySession> m_session;
    CountingSurface m_surface;
    QList<State> m_states;
    QStringList m_logs, m_errors;
    QList<ScrcpySession::Stats> m_stats;
    bool m_statsLogged = false;

    bool streaming() const { return m_session && m_session->state() == State::Streaming; }

    QString statsTrace() const
    {
        QStringList parts;
        for (const ScrcpySession::Stats& s : m_stats)
            parts << QStringLiteral("%1fps/%2Mbps").arg(s.fps, 0, 'f', 1).arg(s.mbps, 0, 'f', 2);
        return parts.join(QLatin1Char(' '));
    }

    AdbResult adb(const QStringList& args, int timeoutMs = kAdbTimeoutMs) { return m_adb->runSync(args, timeoutMs); }

    // Fire-and-forget adb calls of the deployer (tunnel removal) may still be running.
    void waitForAdbChildren(int ms)
    {
        QDeadlineTimer deadline(ms);
        const auto busy = [this] {
            const QList<QProcess*> procs = m_adb->findChildren<QProcess*>();
            return std::any_of(procs.begin(), procs.end(), [](QProcess* p) { return p->state() != QProcess::NotRunning; });
        };
        while (busy() && !deadline.hasExpired())
            QTest::qWait(20);
    }

    void stopSession()
    {
        if (!m_session)
            return;
        m_session->stop();
        QTRY_VERIFY_WITH_TIMEOUT(m_session->state() == State::Stopped, 10000);
    }

    void logStatsOnce()
    {
        if (m_statsLogged || m_stats.isEmpty())
            return;
        m_statsLogged = true;
        // The busiest second (a static screen goes quiet after the first two seconds).
        const ScrcpySession::Stats& s = *std::max_element(
            m_stats.cbegin(), m_stats.cend(), [](const auto& a, const auto& b) { return a.fps < b.fps; });
        qInfo().noquote() << QStringLiteral("peak stats: %1 fps, %2 Mbps, %3 skipped, %4x%5")
                                 .arg(s.fps, 0, 'f', 1)
                                 .arg(s.mbps, 0, 'f', 2)
                                 .arg(s.skippedFrames)
                                 .arg(s.size.width())
                                 .arg(s.size.height());
    }

private slots:
    void initTestCase()
    {
        m_serial = qEnvironmentVariable("SCRCPY_PRO_DEVICE").trimmed();
        if (m_serial.isEmpty())
            QSKIP("set SCRCPY_PRO_DEVICE=ip:port");

        m_adb = std::make_unique<AdbClient>(adbProgram());
        QVERIFY2(QFileInfo::exists(thirdPartyPath("scrcpy-server/scrcpy-server-v3.3.4")),
                 "scrcpy-server/scrcpy-server-v3.3.4 is missing below " SP_THIRD_PARTY_DIR);

        const AdbResult connect = adb({QStringLiteral("connect"), m_serial}, kConnectTimeoutMs);
        const QString out = connect.combined();
        QVERIFY2(connect.ok() && (out.contains(QLatin1String("connected to")) || out.contains(QLatin1String("already connected"))),
                 qPrintable(QStringLiteral("adb connect %1: %2").arg(m_serial, out)));
        const AdbResult state = adb({QStringLiteral("-s"), m_serial, QStringLiteral("get-state")});
        QVERIFY2(state.ok() && state.stdOut.trimmed() == QLatin1String("device"),
                 qPrintable(QStringLiteral("adb get-state: %1").arg(state.combined())));
        qInfo().noquote() << QStringLiteral("adb: %1 (%2)").arg(m_adb->program(), out);
    }

    void cleanup()
    {
        if (QTest::currentTestFailed() && m_session) {
            qInfo().noquote() << QStringLiteral("session log:\n") + m_logs.join(QLatin1Char('\n'));
            stopSession();   // later cases skip
        }
    }

    void cleanupTestCase()
    {
        if (!m_session)
            return;
        m_session->detachSurface();
        stopSession();
        m_session.reset();
        waitForAdbChildren(5000);
    }

    void streams_live()
    {
        SessionOptions options;          // h264, maxSize 1080, stayAwake + showTouches, autoReconnect
        options.turnScreenOff = false;   // keep the phone's screen visible while the test runs
        m_session = std::make_unique<ScrcpySession>(m_adb.get(), m_serial, options,
                                                    thirdPartyPath("scrcpy-server/scrcpy-server-v3.3.4"));
        ScrcpySession* s = m_session.get();
        connect(s, &ScrcpySession::stateChanged, this, [this](State st) { m_states << st; });
        connect(s, &ScrcpySession::log, this, [this](const QString& l) { m_logs << l; });
        connect(s, &ScrcpySession::errorOccurred, this, [this](const QString& e) { m_errors << e; });
        connect(s, &ScrcpySession::statsChanged, this, [this](const ScrcpySession::Stats& st) { m_stats << st; });
        m_session->attachSurface(&m_surface);

        QElapsedTimer clock;
        clock.start();
        m_session->start();
        QTRY_VERIFY_WITH_TIMEOUT(m_session->state() == State::Streaming || m_session->state() == State::Stopped,
                                 kStreamingTimeoutMs);
        QVERIFY2(m_session->state() == State::Streaming, qPrintable(m_errors.join(QLatin1String("; "))));
        const qint64 toStreaming = clock.elapsed();

        bool ok = false;
        int minFrames = qEnvironmentVariableIntValue("SCRCPY_PRO_DEVICE_MIN_FRAMES", &ok);
        if (!ok || minFrames <= 0)
            minFrames = kDefaultMinFrames;
        const int framesAtStreaming = m_surface.presented;
        clock.restart();
        // The whole window, so the report quotes a comparable count (stops early only on a drop).
        (void)QTest::qWaitFor([&] { return !streaming(); }, kFrameWindowMs);
        const qint64 toFrames = clock.elapsed();
        const int frames = m_surface.presented - framesAtStreaming;
        QVERIFY2(streaming(), qPrintable(m_errors.join(QLatin1String("; "))));
        QVERIFY2(frames >= minFrames, qPrintable(QStringLiteral("%1 frames in %2 ms (need %3); stats %4")
                                                     .arg(frames).arg(toFrames).arg(minFrames).arg(statsTrace())));

        QVERIFY(!m_session->videoSize().isEmpty());
        QCOMPARE(m_surface.presentedFrameSize(), m_session->videoSize());
        QVERIFY(m_errors.isEmpty());
        qInfo().noquote() << QStringLiteral("device \"%1\": Streaming after %2 ms, %3 frames presented in %4 ms, video %5x%6")
                                 .arg(m_session->deviceName())
                                 .arg(toStreaming)
                                 .arg(frames)
                                 .arg(toFrames)
                                 .arg(m_session->videoSize().width())
                                 .arg(m_session->videoSize().height());
        qInfo().noquote() << QStringLiteral("stats per second: ") + statsTrace();
        // The first statsChanged() comes one interval after the decoder started.
        QTRY_VERIFY_WITH_TIMEOUT(!m_stats.isEmpty(), 2 * ScrcpySession::kStatsIntervalMs);
        logStatsOnce();
    }

    void back_key_round_trip()
    {
        REQUIRE_STREAMING();
        const int errorsBefore = int(m_errors.size());
        const int logsBefore = int(m_logs.size());
        m_session->sendControl(proto::injectKeycode(proto::KeyAction::Down, proto::akey::Back, 0, 0));
        m_session->sendControl(proto::injectKeycode(proto::KeyAction::Up, proto::akey::Back, 0, 0));
        QTest::qWait(kNoErrorWindowMs);
        QCOMPARE(int(m_errors.size()), errorsBefore);
        QVERIFY(streaming());
        // A failed write on the control socket is logged (and ends the session), never silent.
        const QStringList after = m_logs.mid(logsBefore);
        QVERIFY2(!after.contains(QLatin1String("control: send failed")), qPrintable(after.join(QLatin1Char('\n'))));
    }

    // The brief asked for "requestKeyFrame() produces a new config packet (count via a rawPacket
    // spy)", but ScrcpySession exposes no packet-level signal: VideoStreamReader::packet stays
    // inside the pipeline (R -> D). What is observable is the contract that matters to the user:
    // RESET_VIDEO makes the server restart its encoder (new config packet + key frame), which the
    // decoder must take without errors, so a new frame arrives and the session stays Streaming
    // with no decode error logged and no reconnect. On a static screen this is a real round trip:
    // the encoder has gone quiet (see kDefaultMinFrames), so the only source of a new frame within
    // 2 s is the restart RESET_VIDEO caused. With a moving screen the frame proves less (logged).
    void key_frame_request()
    {
        REQUIRE_STREAMING();
        const int logsBefore = int(m_logs.size());
        QElapsedTimer quiet;
        quiet.start();
        int seen = m_surface.presented;
        (void)QTest::qWaitFor([&] {
            if (m_surface.presented != seen) {
                seen = m_surface.presented;
                quiet.restart();
            }
            return quiet.elapsed() >= kQuietMs || !streaming();
        }, kQuietTimeoutMs);
        const bool wasQuiet = quiet.elapsed() >= kQuietMs;
        QVERIFY(streaming());

        const int presentedBefore = m_surface.presented;
        QElapsedTimer clock;
        clock.start();
        m_session->requestKeyFrame();
        QTRY_VERIFY_WITH_TIMEOUT(m_surface.presented > presentedBefore, kKeyFrameTimeoutMs);
        const qint64 toFrame = clock.elapsed();
        QTest::qWait(500);   // let the frames right after the encoder restart decode too
        QVERIFY(streaming());
        QCOMPARE(m_session->attempt(), 0);
        const QStringList after = m_logs.mid(logsBefore);
        const bool decodeErrors = std::any_of(after.cbegin(), after.cend(),
                                              [](const QString& l) { return l.startsWith(QLatin1String("decode error")); });
        QVERIFY2(!decodeErrors, qPrintable(after.join(QLatin1Char('\n'))));
        QVERIFY(m_errors.isEmpty());
        qInfo().noquote() << QStringLiteral("new frame %1 ms after RESET_VIDEO (%2; %3 frames since it)")
                                 .arg(toFrame)
                                 .arg(wasQuiet ? QStringLiteral("stream was quiet for %1 ms before").arg(kQuietMs)
                                               : QStringLiteral("screen was moving, the frame is not proof"))
                                 .arg(m_surface.presented - presentedBefore);
    }

    void clipboard_from_device()
    {
        REQUIRE_STREAMING();
        // A device -> client CLIPBOARD message needs a copy on the phone (user interaction), and
        // provoking one from here would overwrite the user's clipboard. Covered by the fake-server
        // test in scrcpy_session_test.
        QSKIP("needs a copy on the phone (user interaction)");
    }

    void stop_is_clean()
    {
        REQUIRE_STREAMING();
        logStatsOnce();
        // The deployer's adb command lines carry the session's socket name (scrcpy_<scid>).
        QSet<QString> socketNames;
        const QRegularExpression re(QStringLiteral("scrcpy_[0-9a-f]{8}"));
        for (const QString& line : std::as_const(m_logs)) {
            for (auto it = re.globalMatch(line); it.hasNext();)
                socketNames.insert(it.next().captured());
        }
        QVERIFY2(!socketNames.isEmpty(), qPrintable(m_logs.join(QLatin1Char('\n'))));

        QElapsedTimer clock;
        clock.start();
        m_session->stop();
        QTRY_VERIFY_WITH_TIMEOUT(m_session->state() == State::Stopped, kStopTimeoutMs);
        const qint64 toStopped = clock.elapsed();
        QVERIFY(m_errors.isEmpty());   // a user stop is not an error
        QVERIFY(m_states.contains(State::Stopping));
        waitForAdbChildren(5000);

        const AdbResult ls = adb({QStringLiteral("-s"), m_serial, QStringLiteral("shell"), QStringLiteral("ls"),
                                  QStringLiteral("/data/local/tmp")});
        QVERIFY2(ls.ok(), qPrintable(ls.combined()));
        const QString jarName = QFileInfo(QString::fromLatin1(ServerDeployer::kDeviceJarPath)).fileName();
        QVERIFY2(!ls.stdOut.split(QLatin1Char('\n')).contains(jarName), qPrintable(ls.stdOut));

        const AdbResult forwards = adb({QStringLiteral("forward"), QStringLiteral("--list")});
        const AdbResult reverses = adb({QStringLiteral("-s"), m_serial, QStringLiteral("reverse"), QStringLiteral("--list")});
        QVERIFY2(forwards.ok(), qPrintable(forwards.combined()));
        QVERIFY2(reverses.ok(), qPrintable(reverses.combined()));
        for (const QString& name : std::as_const(socketNames)) {
            QVERIFY2(!forwards.stdOut.contains(name), qPrintable(forwards.stdOut));
            QVERIFY2(!reverses.stdOut.contains(name), qPrintable(reverses.stdOut));
        }

        // Our server process must be gone from the phone too (the CleanUp helper it forks carries no
        // scid and exits on its own once the server is dead). Matched by scid because another
        // client's scrcpy server may legitimately run on the same phone.
        QStringList scidArgs;
        for (const QString& name : std::as_const(socketNames))
            scidArgs << QStringLiteral("scid=") + name.mid(int(qstrlen("scrcpy_")));
        AdbResult ps;
        const auto serverGone = [&] {
            ps = adb({QStringLiteral("-s"), m_serial, QStringLiteral("shell"), QStringLiteral("ps"), QStringLiteral("-A"),
                      QStringLiteral("-o"), QStringLiteral("ARGS")});
            return ps.ok() && std::none_of(scidArgs.cbegin(), scidArgs.cend(), [&](const QString& a) { return ps.stdOut.contains(a); });
        };
        QVERIFY2(QTest::qWaitFor(serverGone, kStopTimeoutMs), qPrintable(ps.combined()));
        qInfo().noquote() << QStringLiteral("Stopped %1 ms after stop(); %2 not in /data/local/tmp; no tunnel or process left for %3")
                                 .arg(toStopped)
                                 .arg(jarName, QStringList(socketNames.values()).join(QLatin1String(", ")));
    }

    // Its own session (after stop_is_clean): with the UHID keyboard option the device gets a new
    // input device for as long as the session lives. Only left Shift is tapped (no visible effect).
    void uhid_keyboard_appears_on_device()
    {
        // The server names the device "scrcpy"; dumpsys lists input devices as "  <id>: <name>".
        const auto keyboardListed = [this] {
            const AdbResult r = adb({QStringLiteral("-s"), m_serial, QStringLiteral("shell"), QStringLiteral("dumpsys"),
                                     QStringLiteral("input")}, 15000);
            const QRegularExpression re(QStringLiteral("^\\s+-?\\d+: scrcpy\\s*$"), QRegularExpression::MultilineOption);
            return r.ok() && re.match(r.stdOut).hasMatch();
        };
        QVERIFY2(!keyboardListed(), "an input device named scrcpy exists before the session (another scrcpy running?)");

        SessionOptions options;
        options.turnScreenOff = false;
        options.keyboard = SessionOptions::Keyboard::Uhid;
        m_session = std::make_unique<ScrcpySession>(m_adb.get(), m_serial, options,
                                                    thirdPartyPath("scrcpy-server/scrcpy-server-v3.3.4"));
        m_errors.clear();
        m_logs.clear();
        connect(m_session.get(), &ScrcpySession::log, this, [this](const QString& l) { m_logs << l; });
        connect(m_session.get(), &ScrcpySession::errorOccurred, this, [this](const QString& e) { m_errors << e; });
        m_session->attachSurface(&m_surface);
        m_session->start();
        QTRY_VERIFY_WITH_TIMEOUT(m_session->state() == State::Streaming || m_session->state() == State::Stopped,
                                 kStreamingTimeoutMs);
        QVERIFY2(m_session->state() == State::Streaming, qPrintable(m_errors.join(QLatin1String("; "))));

        QVERIFY2(QTest::qWaitFor(keyboardListed, 8000), qPrintable(m_logs.join(QLatin1Char('\n'))));
        qInfo("the device lists the UHID keyboard as input device \"scrcpy\"");

        m_session->sendHidKey(0xE1, true);
        m_session->sendHidKey(0xE1, false);
        QTest::qWait(kNoErrorWindowMs);
        QVERIFY2(m_errors.isEmpty(), qPrintable(m_errors.join(QLatin1String("; "))));
        QVERIFY(m_session->state() == State::Streaming);
        QVERIFY2(!m_logs.contains(QLatin1String("control: send failed")), qPrintable(m_logs.join(QLatin1Char('\n'))));

        m_session->stop();
        QTRY_VERIFY_WITH_TIMEOUT(m_session->state() == State::Stopped, kStopTimeoutMs);
        waitForAdbChildren(5000);
        QVERIFY2(QTest::qWaitFor([&] { return !keyboardListed(); }, 8000),
                 "the UHID keyboard is still listed after the session stopped");
    }

    // Its own session: with the audio option the device sends PCM (silence included) from the
    // start. The phone's own speaker is quiet while this runs.
    void audio_is_captured()
    {
        SessionOptions options;
        options.turnScreenOff = false;
        options.audio = true;
        m_session = std::make_unique<ScrcpySession>(m_adb.get(), m_serial, options,
                                                    thirdPartyPath("scrcpy-server/scrcpy-server-v3.3.4"));
        m_errors.clear();
        m_logs.clear();
        int started = 0;
        qint64 bytes = 0;
        QStringList stopped;
        connect(m_session.get(), &ScrcpySession::log, this, [this](const QString& l) { m_logs << l; });
        connect(m_session.get(), &ScrcpySession::errorOccurred, this, [this](const QString& e) { m_errors << e; });
        connect(m_session.get(), &ScrcpySession::audioStarted, this, [&] { ++started; });
        connect(m_session.get(), &ScrcpySession::audioData, this, [&](const QByteArray& d) { bytes += d.size(); });
        connect(m_session.get(), &ScrcpySession::audioStopped, this, [&](const QString& r) { stopped << r; });
        m_session->attachSurface(&m_surface);
        // Recorded from the first packet, sound included (kept for a look with ffprobe).
        const QString record = QDir::temp().filePath(QStringLiteral("scrcpy_pro-device-audio.mkv"));
        QFile::remove(record);
        m_session->startRecording(record, Recorder::Container::Mkv);
        m_session->start();
        QTRY_VERIFY_WITH_TIMEOUT(m_session->state() == State::Streaming || m_session->state() == State::Stopped,
                                 kStreamingTimeoutMs);
        QVERIFY2(m_session->state() == State::Streaming, qPrintable(m_errors.join(QLatin1String("; "))));
        QVERIFY2(QTest::qWaitFor([&] { return started == 1 || !stopped.isEmpty(); }, 8000),
                 qPrintable(m_logs.join(QLatin1Char('\n'))));
        QVERIFY2(stopped.isEmpty(), qPrintable(stopped.join(QLatin1String("; "))));
        QElapsedTimer clock;
        clock.start();
        const qint64 atStart = bytes;
        QTest::qWait(2000);
        const double seconds = double(clock.elapsed()) / 1000.0;
        const double rate = double(bytes - atStart) / seconds;   // 192000 bytes/s nominal
        qInfo().noquote() << QStringLiteral("audio: %1 bytes in %2 s (%3 bytes/s, nominal 192000)")
                                 .arg(bytes - atStart).arg(seconds, 0, 'f', 2).arg(rate, 0, 'f', 0);
        QVERIFY2(rate > 150000 && rate < 240000, qPrintable(QString::number(rate)));
        QVERIFY(m_errors.isEmpty());
        QVERIFY(m_session->state() == State::Streaming);
        QVERIFY2(m_logs.filter(QStringLiteral("audio: opus, 48000 Hz")).size() == 1, qPrintable(m_logs.join(QLatin1Char(10))));

        m_session->stopRecording();
        const QStringList saved = m_logs.filter(QStringLiteral("recording saved"));
        QVERIFY2(saved.size() == 1, qPrintable(m_logs.join(QLatin1Char(10))));
        qInfo().noquote() << saved.first();
        const QRegularExpressionMatch m = QRegularExpression(QStringLiteral("audio: ([0-9]+) packets")).match(saved.first());
        QVERIFY2(m.hasMatch() && m.captured(1).toInt() >= 80, qPrintable(saved.first()));   // 20 ms each, 2 s

        m_session->stop();
        QTRY_VERIFY_WITH_TIMEOUT(m_session->state() == State::Stopped, kStopTimeoutMs);
        waitForAdbChildren(5000);
    }

    // Its own session with the hardware decoding option: frames arrive whether this PC decodes
    // on the GPU or falls back to software; the log says which.
    void hardware_decoding_streams()
    {
        SessionOptions options;
        options.turnScreenOff = false;
        options.hwDecode = true;
        m_session = std::make_unique<ScrcpySession>(m_adb.get(), m_serial, options,
                                                    thirdPartyPath("scrcpy-server/scrcpy-server-v3.3.4"));
        m_errors.clear();
        m_logs.clear();
        connect(m_session.get(), &ScrcpySession::log, this, [this](const QString& l) { m_logs << l; });
        connect(m_session.get(), &ScrcpySession::errorOccurred, this, [this](const QString& e) { m_errors << e; });
        m_session->attachSurface(&m_surface);
        const int framesBefore = m_surface.presented;
        m_session->start();
        QTRY_VERIFY_WITH_TIMEOUT(m_session->state() == State::Streaming || m_session->state() == State::Stopped,
                                 kStreamingTimeoutMs);
        QVERIFY2(m_session->state() == State::Streaming, qPrintable(m_errors.join(QLatin1String("; "))));
        // A key frame request makes the device send pictures even when its screen is static.
        m_session->requestKeyFrame();
        QTest::qWait(1500);
        m_session->requestKeyFrame();
        QTRY_VERIFY2_WITH_TIMEOUT(m_surface.presented - framesBefore >= 3, qPrintable(m_logs.join(QLatin1Char('\n'))), 5000);
        const QStringList decoderLines = m_logs.filter(QStringLiteral("decoder: "));
        QVERIFY2(!decoderLines.isEmpty(), qPrintable(m_logs.join(QLatin1Char('\n'))));
        qInfo().noquote() << decoderLines.first() << QStringLiteral("- %1 frames").arg(m_surface.presented - framesBefore);
        QVERIFY2(m_errors.isEmpty(), qPrintable(m_errors.join(QLatin1String("; "))));
        QVERIFY(m_session->state() == State::Streaming);

        m_session->stop();
        QTRY_VERIFY_WITH_TIMEOUT(m_session->state() == State::Stopped, kStopTimeoutMs);
        waitForAdbChildren(5000);
    }
};

QTEST_GUILESS_MAIN(DeviceIntegrationTest)
#include "device_integration_test.moc"
