#include "sp/IVideoSurface.h"
#include "sp/SessionOptions.h"
#include "sp/VideoFrame.h"
#include "sp/adb/AdbClient.h"
#include "sp/net/Socket.h"
#include "sp/protocol/Constants.h"
#include "sp/protocol/ControlMessage.h"
#include "sp/session/ControlWriter.h"
#include "sp/session/ScrcpySession.h"
#include "sp/video/Recorder.h"

extern "C" {
#include <libavformat/avformat.h>
#include <libavutil/log.h>
}

#include <QDeadlineTimer>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QHostAddress>
#include <QPointer>
#include <QProcess>
#include <QSignalSpy>
#include <QTcpServer>
#include <QTemporaryDir>
#include <QThread>
#include <QtEndian>
#include <QRegularExpression>
#include <QtTest>

#include <algorithm>
#include <memory>

using namespace sp;
using State = ScrcpySession::State;

namespace {

const QString kSerial = QStringLiteral("192.168.1.190:5555");
const QString kJar = QStringLiteral("C:/fake/scrcpy-server-v3.3.4");
const QString kFixtureName = QStringLiteral("Pixel 8 Pro");
const QSize kPortrait(216, 480), kLandscape(480, 216);   // the fixture rotates after packet 14 and back

quint16 freePort()
{
    QTcpServer probe;
    if (!probe.listen(QHostAddress::LocalHost, 0))
        return 0;
    return probe.serverPort();
}

QStringList readLines(const QString& path)
{
    QFile f(path);
    if (!f.open(QIODevice::ReadOnly | QIODevice::Text))
        return {};
    return QString::fromUtf8(f.readAll()).split(QLatin1Char('\n'), Qt::SkipEmptyParts);
}

QByteArray readBytes(const QString& path)
{
    QFile f(path);
    return f.open(QIODevice::ReadOnly) ? f.readAll() : QByteArray();
}

int countContaining(const QStringList& lines, const QString& needle)
{
    return int(std::count_if(lines.cbegin(), lines.cend(), [&](const QString& l) { return l.contains(needle); }));
}

// Video packets libavformat reads from a recorded file; -1 when it does not open as a video file.
int probePackets(const QString& path)
{
    AVFormatContext* ctx = nullptr;
    if (avformat_open_input(&ctx, path.toUtf8().constData(), nullptr, nullptr) < 0)
        return -1;
    int packets = -1;
    if (avformat_find_stream_info(ctx, nullptr) >= 0 && ctx->nb_streams == 1
        && ctx->streams[0]->codecpar->codec_id == AV_CODEC_ID_H264) {
        packets = 0;
        AVPacket* pkt = av_packet_alloc();
        while (av_read_frame(ctx, pkt) >= 0) {
            ++packets;
            av_packet_unref(pkt);
        }
        av_packet_free(&pkt);
    }
    avformat_close_input(&ctx);
    return packets;
}

int probeStreams(const QString& path)
{
    AVFormatContext* ctx = nullptr;
    if (avformat_open_input(&ctx, path.toUtf8().constData(), nullptr, nullptr) < 0)
        return -1;
    const int streams = avformat_find_stream_info(ctx, nullptr) >= 0 ? int(ctx->nb_streams) : -1;
    avformat_close_input(&ctx);
    return streams;
}

// Test double for the video view: records what was presented.
class RecordingSurface : public IVideoSurface
{
public:
    void present(const VideoFrame& frame) override
    {
        sizes << frame.size();
        m_last = frame.size();
    }
    QSize presentedFrameSize() const override { return m_last; }
    QRect displayedVideoRect() const override { return QRect(QPoint(0, 0), m_last); }

    QList<QSize> sizes;

private:
    QSize m_last{0, 0};
};

// One session wired to the fake adb (forward mode) + fake server, recording every signal.
struct Harness
{
    std::unique_ptr<AdbClient> adb;
    std::unique_ptr<ScrcpySession> session;
    QList<State> states;
    QStringList logs, errors, clipboards, names, recordFailures;
    QList<QPair<bool, QString>> recordChanges;
    QList<QSize> sizes;
    QList<ScrcpySession::Stats> stats;
    int frameReady = 0;

    Harness(const SessionOptions& options, quint16 port)
        : adb(std::make_unique<AdbClient>(QStringLiteral(TESTS_PYTHON), QStringList{QStringLiteral(TESTS_DIR "/fake_adb.py")}))
        , session(std::make_unique<ScrcpySession>(adb.get(), kSerial, options, kJar))
    {
        session->setPortRange(port, port);
        ScrcpySession* s = session.get();
        QObject::connect(s, &ScrcpySession::stateChanged, s, [this](State st) { states << st; });
        QObject::connect(s, &ScrcpySession::log, s, [this](const QString& l) { logs << l; });
        QObject::connect(s, &ScrcpySession::errorOccurred, s, [this](const QString& e) { errors << e; });
        QObject::connect(s, &ScrcpySession::clipboardReceived, s, [this](const QString& t) { clipboards << t; });
        QObject::connect(s, &ScrcpySession::deviceNameChanged, s, [this](const QString& n) { names << n; });
        QObject::connect(s, &ScrcpySession::videoSizeChanged, s, [this](const QSize& z) { sizes << z; });
        QObject::connect(s, &ScrcpySession::statsChanged, s, [this](const ScrcpySession::Stats& st) { stats << st; });
        QObject::connect(s, &ScrcpySession::frameReady, s, [this] { ++frameReady; });
        QObject::connect(s, &ScrcpySession::recordingChanged, s,
                         [this](bool on, const QString& path) { recordChanges << qMakePair(on, path); });
        QObject::connect(s, &ScrcpySession::recordingFailed, s, [this](const QString& r) { recordFailures << r; });
    }

    ~Harness()
    {
        session.reset();   // joins the threads and stops (kills) the fake server
        QDeadlineTimer deadline(5000);   // fire-and-forget "forward --remove" may still run
        while (adbBusy() && !deadline.hasExpired())
            QTest::qWait(20);
        const QList<QProcess*> procs = adb->findChildren<QProcess*>();
        for (QProcess* p : procs) {
            if (p->state() != QProcess::NotRunning) {
                p->kill();
                p->waitForFinished(3000);
            }
        }
    }

    bool adbBusy() const
    {
        const QList<QProcess*> procs = adb->findChildren<QProcess*>();
        return std::any_of(procs.begin(), procs.end(), [](QProcess* p) { return p->state() != QProcess::NotRunning; });
    }

    QList<QThread*> threads() const { return session->findChildren<QThread*>(QString(), Qt::FindDirectChildrenOnly); }

    QStringList threadNames() const
    {
        QStringList n;
        for (QThread* t : threads())
            n << t->objectName();
        n.sort();
        return n;
    }

    int count(State s) const { return int(states.count(s)); }
    QString trace() const { return logs.join(QLatin1Char('\n')); }
};

// A connected loopback pair: `a` for the code under test, `b` for the test playing the device.
bool socketPair(net::Socket& a, net::Socket& b)
{
    for (int attempt = 0; attempt < 20; ++attempt) {
        const quint16 port = freePort();
        net::Socket listener;
        if (port == 0 || !listener.listen(QStringLiteral("127.0.0.1"), port, 1))
            continue;
        if (!a.connect(QStringLiteral("127.0.0.1"), port, 2000))
            return false;
        std::optional<net::Socket> accepted = listener.accept(2000);
        if (!accepted)
            return false;
        b = std::move(*accepted);
        return true;
    }
    return false;
}

// Reads until the peer has been quiet for `quietMs`.
QByteArray drain(net::Socket& peer, int quietMs = 500)
{
    QByteArray got;
    char buf[4096];
    for (;;) {
        const int n = peer.recvSome(buf, int(sizeof buf), quietMs);
        if (n <= 0)
            return got;
        got.append(buf, n);
    }
}

// Splits a stream of INJECT_TOUCH (32 bytes) and INJECT_KEYCODE (14 bytes) messages.
QList<QByteArray> splitMessages(const QByteArray& bytes, bool* ok)
{
    QList<QByteArray> out;
    qsizetype pos = 0;
    *ok = true;
    while (pos < bytes.size()) {
        const auto type = proto::ControlType(quint8(bytes[pos]));
        const int len = type == proto::ControlType::InjectTouch ? 32 : type == proto::ControlType::InjectKeycode ? 14 : 0;
        if (len == 0 || pos + len > bytes.size()) {
            *ok = false;
            return out;
        }
        out << bytes.mid(pos, len);
        pos += len;
    }
    return out;
}

QByteArray move(int x, quint64 pointer = proto::kPointerGenericFinger)
{
    return proto::injectTouch(proto::MotionAction::Move, pointer, QPoint(x, x), QSize(216, 480), 1.0f, 0, proto::kButtonPrimary);
}

int touchX(const QByteArray& msg) { return qFromBigEndian<qint32>(msg.constData() + 10); }

// A ControlWriter on its own QThread (started by start()); joined and deleted on destruction.
struct WriterThread
{
    QThread thread;
    ControlWriter* writer;
    bool done = false, error = false;
    QObject context;

    explicit WriterThread(net::Socket socket) : writer(new ControlWriter(std::move(socket)))
    {
        writer->moveToThread(&thread);
        QObject::connect(&thread, &QThread::started, writer, &ControlWriter::run);
        QObject::connect(writer, &ControlWriter::finished, &thread, &QThread::quit, Qt::DirectConnection);
        QObject::connect(writer, &ControlWriter::finished, &context, [this](bool e) {
            done = true;
            error = e;
        });
    }
    ~WriterThread()
    {
        writer->stop();
        thread.wait(5000);
        delete writer;
    }
};

} // namespace

class ScrcpySessionTest : public QObject
{
    Q_OBJECT

    QTemporaryDir m_dir;
    QString m_adbLog;
    int m_counter = 0;
    quint16 m_port = 0;

private slots:
    void initTestCase()
    {
        av_log_set_level(AV_LOG_ERROR);   // pristine output: no demuxer chatter from the probes
    }

    void init()
    {
        QVERIFY(m_dir.isValid());
        m_adbLog = m_dir.filePath(QStringLiteral("adb-%1.log").arg(++m_counter));
        qputenv("FAKE_ADB_LOG", m_adbLog.toLocal8Bit());
        qputenv("FAKE_ADB_SCENARIO", "noreverse");   // forward mode
        m_port = freePort();
        QVERIFY(m_port != 0);
        qputenv("FAKE_SCRCPY_PORT", QByteArray::number(m_port));
        qunsetenv("FAKE_SCRCPY_FLAGS");
    }

    void cleanup()
    {
        qunsetenv("FAKE_ADB_SCENARIO");
        qunsetenv("FAKE_SCRCPY_PORT");
        qunsetenv("FAKE_SCRCPY_FLAGS");
        qunsetenv("FAKE_ADB_LOG");
    }

    void streams_fixture_end_to_end()
    {
        qputenv("FAKE_SCRCPY_FLAGS", "--rate 60");
        Harness h(SessionOptions{}, m_port);
        RecordingSurface surface;
        h.session->attachSurface(&surface);
        QCOMPARE(h.session->state(), State::Idle);
        QCOMPARE(h.session->serial(), kSerial);
        h.session->start();
        QTRY_VERIFY2_WITH_TIMEOUT(h.count(State::Streaming) == 1, qPrintable(h.trace()), 8000);
        QCOMPARE(h.session->deviceName(), kFixtureName);
        QCOMPARE(h.names, QStringList{kFixtureName});

        // Every rotation of the fixture shows up, ending in portrait (frames 216x480*12 480x216*53 216x480*17).
        QTRY_VERIFY2_WITH_TIMEOUT(h.sizes.size() >= 2 && h.sizes.last() == kPortrait && h.sizes.contains(kLandscape),
                                  qPrintable(h.trace()), 10000);
        QCOMPARE(h.session->videoSize(), kPortrait);
        QVERIFY2(h.frameReady >= 10, qPrintable(QString::number(h.frameReady)));
        QVERIFY(surface.sizes.size() >= 10);
        QVERIFY(surface.sizes.contains(kLandscape));
        QCOMPARE(surface.sizes.last(), kPortrait);
        QCOMPARE(h.session->lastFrame().size(), kPortrait);
        QVERIFY(h.errors.isEmpty());

        QTRY_VERIFY_WITH_TIMEOUT(!h.stats.isEmpty(), 3000);
        QVERIFY(h.session->stats().size.isValid());
        QVERIFY(std::any_of(h.stats.cbegin(), h.stats.cend(),
                            [](const ScrcpySession::Stats& st) { return st.fps > 0 && st.mbps > 0; }));

        const QList<QThread*> threads = h.threads();
        QCOMPARE(h.threadNames(), (QStringList{QStringLiteral("C"), QStringLiteral("D"), QStringLiteral("R"), QStringLiteral("X")}));
        QList<QPointer<QThread>> watched;
        for (QThread* t : threads) {
            QVERIFY(t->isRunning());
            watched << QPointer<QThread>(t);
        }

        // A late attach presents the newest frame at once.
        RecordingSurface second;
        h.session->attachSurface(&second);
        QCOMPARE(second.sizes.size(), 1);
        QCOMPARE(second.sizes.first(), kPortrait);
        h.session->detachSurface();

        QElapsedTimer timer;
        timer.start();
        h.session->stop();
        h.session->stop();   // idempotent
        QTRY_VERIFY_WITH_TIMEOUT(h.session->state() == State::Stopped, 3000);
        QVERIFY2(timer.elapsed() < 3000, qPrintable(QString::number(timer.elapsed())));
        QCOMPARE(h.states, (QList<State>{State::Deploying, State::Connecting, State::Streaming, State::Stopping, State::Stopped}));
        QVERIFY(h.threads().isEmpty());
        for (const QPointer<QThread>& t : watched)
            QVERIFY(t.isNull());   // joined and deleted
        QVERIFY(h.errors.isEmpty());
        QVERIFY(h.logs.contains(QStringLiteral("state: Streaming")));
    }

    void view_only_has_no_control_threads()
    {
        SessionOptions options;
        options.viewOnly = true;
        Harness h(options, m_port);
        h.session->start();
        QTRY_VERIFY2_WITH_TIMEOUT(h.count(State::Streaming) == 1, qPrintable(h.trace()), 8000);
        QCOMPARE(h.threadNames(), (QStringList{QStringLiteral("D"), QStringLiteral("R")}));
        // Decoding goes on without a surface; attaching one presents the newest frame at once.
        QTRY_VERIFY_WITH_TIMEOUT(h.sizes.contains(kLandscape), 8000);
        RecordingSurface surface;
        h.session->attachSurface(&surface);
        QCOMPARE(surface.sizes.size(), 1);
        QVERIFY(surface.sizes.first().isValid());
        h.session->sendControl(proto::resetVideo());   // ignored, no crash
        h.session->sendClipboardAndPaste(QStringLiteral("x"));
        h.session->stop();
        QTRY_VERIFY_WITH_TIMEOUT(h.session->state() == State::Stopped, 3000);
        QVERIFY(h.threads().isEmpty());
        QVERIFY(h.errors.isEmpty());
        const QStringList calls = readLines(m_adbLog);
        QCOMPARE(countContaining(calls, QStringLiteral(" control=false")), 1);
    }

    void reconnect_after_server_exit()
    {
        // ~2 s of streaming before the server dies: a shorter stream can end before the deployer
        // has finished its own handshake under load (seen once: "server exited before connecting").
        qputenv("FAKE_SCRCPY_FLAGS", "--rate 10 --exit-after 20");
        Harness h(SessionOptions{}, m_port);
        h.session->start();
        QTRY_VERIFY2_WITH_TIMEOUT(h.count(State::Reconnecting) >= 1, qPrintable(h.trace()), 8000);
        QTRY_VERIFY2_WITH_TIMEOUT(h.count(State::Streaming) >= 2, qPrintable(h.trace()), 10000);
        const int firstReconnect = int(h.states.indexOf(State::Reconnecting));
        QVERIFY(firstReconnect > int(h.states.indexOf(State::Streaming)));
        QCOMPARE(h.states.mid(firstReconnect, 4),
                 (QList<State>{State::Reconnecting, State::Deploying, State::Connecting, State::Streaming}));
        QVERIFY2(countContaining(h.logs, QStringLiteral("attempt 1/3")) >= 1, qPrintable(h.trace()));
        QVERIFY(h.session->attempt() >= 1);
        QVERIFY(h.errors.isEmpty());
        QVERIFY(countContaining(readLines(m_adbLog), QStringLiteral(" shell CLASSPATH=")) >= 2);

        h.session->stop();
        QTRY_VERIFY_WITH_TIMEOUT(h.session->state() == State::Stopped, 4000);
        QVERIFY(h.threads().isEmpty());
    }

    void user_stop_does_not_reconnect()
    {
        Harness h(SessionOptions{}, m_port);
        h.session->start();
        QTRY_VERIFY2_WITH_TIMEOUT(h.count(State::Streaming) == 1, qPrintable(h.trace()), 8000);
        h.session->stop();
        QTRY_VERIFY_WITH_TIMEOUT(h.session->state() == State::Stopped, 3000);
        QTest::qWait(ScrcpySession::kReconnectDelayMs + 500);
        QCOMPARE(h.states.last(), State::Stopped);
        QCOMPARE(h.count(State::Reconnecting), 0);
        QCOMPARE(h.count(State::Deploying), 1);
        QCOMPARE(h.session->attempt(), 0);
        QCOMPARE(countContaining(readLines(m_adbLog), QStringLiteral(" shell CLASSPATH=")), 1);
        QVERIFY(h.errors.isEmpty());
    }

    // options.audio: a third socket between video and control; the device's Opus is decoded.
    void opus_audio_is_decoded()
    {
        SessionOptions options;
        options.audio = true;
        Harness h(options, m_port);
        QByteArray pcm;
        QObject::connect(h.session.get(), &ScrcpySession::audioData, h.session.get(), [&](const QByteArray& d) { pcm += d; });
        h.session->start();
        QTRY_VERIFY2_WITH_TIMEOUT(h.session->state() == State::Streaming, qPrintable(h.trace()), 8000);
        QVERIFY2(readLines(m_adbLog).join(QLatin1Char(' ')).contains(QStringLiteral("audio_codec=opus")), qPrintable(h.trace()));
        QTRY_VERIFY2_WITH_TIMEOUT(pcm.size() > 50 * 960 * 4 - 4000, qPrintable(h.trace()), 5000);   // about 1 s of sound
        QVERIFY(pcm.size() <= 51 * 960 * 4);
        QCOMPARE(pcm.size() % 4, 0);
        int peak = 0;
        const auto* samples = reinterpret_cast<const qint16*>(pcm.constData());
        for (qsizetype i = 0; i < pcm.size() / 2; ++i)
            peak = qMax(peak, qAbs(int(samples[i])));
        QVERIFY2(peak > 2000, qPrintable(QString::number(peak)));   // the fixture's tone, not silence
        QVERIFY2(h.logs.contains(QStringLiteral("audio: opus, 48000 Hz, 2 channels")), qPrintable(h.trace()));
        h.session->stop();
        QTRY_VERIFY_WITH_TIMEOUT(h.session->state() == State::Stopped, 3000);
        QVERIFY(h.errors.isEmpty());
    }

    // A recording that starts with the session holds the sound as a second stream.
    void records_audio_with_the_video()
    {
        qputenv("FAKE_SCRCPY_FLAGS", "--rate 30");
        SessionOptions options;
        options.audio = true;
        Harness h(options, m_port);
        const QString path = m_dir.filePath(QStringLiteral("rec-audio-%1.mkv").arg(m_counter));
        h.session->startRecording(path, Recorder::Container::Mkv);
        h.session->start();
        QTRY_VERIFY2_WITH_TIMEOUT(h.count(State::Streaming) == 1, qPrintable(h.trace()), 8000);
        QTest::qWait(2000);   // the fake's second of sound and 60 pictures
        h.session->stopRecording();
        QVERIFY2(h.recordFailures.isEmpty(), qPrintable(h.recordFailures.join(QLatin1Char(10))));
        const QStringList saved = h.logs.filter(QStringLiteral("recording saved"));
        QCOMPARE(saved.size(), 1);
        const QRegularExpressionMatch m = QRegularExpression(QStringLiteral(", audio: (%1d+) packets%1)").arg(QLatin1Char(92))).match(saved.first());
        QVERIFY2(m.hasMatch(), qPrintable(saved.first()));
        QVERIFY2(m.captured(1).toInt() >= 45, qPrintable(saved.first()));
        QCOMPARE(probeStreams(path), 2);
        h.session->stop();
        QTRY_VERIFY_WITH_TIMEOUT(h.session->state() == State::Stopped, 3000);
    }

    // A build without an Opus decoder asks for raw PCM (audioRaw), handed on in order.
    void audio_is_forwarded()
    {
        SessionOptions options;
        options.audio = true;
        options.audioRaw = true;
        Harness h(options, m_port);
        int started = 0, rate = 0, channels = 0;
        QByteArray pcm;
        QStringList stopped;
        QObject::connect(h.session.get(), &ScrcpySession::audioStarted, h.session.get(), [&](int r, int c) {
            ++started;
            rate = r;
            channels = c;
        });
        QObject::connect(h.session.get(), &ScrcpySession::audioData, h.session.get(), [&](const QByteArray& d) { pcm += d; });
        QObject::connect(h.session.get(), &ScrcpySession::audioStopped, h.session.get(), [&](const QString& r) { stopped << r; });
        h.session->start();
        QTRY_VERIFY2_WITH_TIMEOUT(h.session->state() == State::Streaming, qPrintable(h.trace()), 8000);
        QVERIFY2(readLines(m_adbLog).join(QLatin1Char(' ')).contains(QStringLiteral("audio_codec=raw")), qPrintable(h.trace()));
        QTRY_COMPARE_WITH_TIMEOUT(int(pcm.size()), 20 * 960 * 4, 5000);   // the fake's whole audio stream
        QCOMPARE(started, 1);
        QCOMPARE(rate, 48000);
        QCOMPARE(channels, 2);
        for (int i = 0; i < pcm.size(); i += 997)
            QCOMPARE(int(uchar(pcm.at(i))), i & 0xFF);
        QVERIFY2(h.logs.contains(QStringLiteral("audio: uncompressed, 48000 Hz, 2 channels")), qPrintable(h.trace()));
        QVERIFY(stopped.isEmpty());

        h.session->stop();
        QTRY_VERIFY_WITH_TIMEOUT(h.session->state() == State::Stopped, 3000);
        QVERIFY(h.errors.isEmpty());
        for (const QString& reason : std::as_const(stopped))
            QVERIFY2(reason.isEmpty(), qPrintable(reason));   // a user stop is not an audio failure
    }

    // A device that cannot capture audio (Android 10) says so on the audio socket; the mirror goes on.
    void audio_disabled_by_device_keeps_the_mirror()
    {
        qputenv("FAKE_SCRCPY_FLAGS", "--audio disabled");
        SessionOptions options;
        options.audio = true;
        Harness h(options, m_port);
        int started = 0;
        QStringList stopped;
        QObject::connect(h.session.get(), &ScrcpySession::audioStarted, h.session.get(), [&] { ++started; });
        QObject::connect(h.session.get(), &ScrcpySession::audioStopped, h.session.get(), [&](const QString& r) { stopped << r; });
        h.session->start();
        QTRY_VERIFY2_WITH_TIMEOUT(h.session->state() == State::Streaming, qPrintable(h.trace()), 8000);
        QTRY_COMPARE_WITH_TIMEOUT(int(stopped.size()), 1, 3000);
        QVERIFY2(stopped.first().contains(QStringLiteral("Android 11")), qPrintable(stopped.first()));
        QCOMPARE(started, 0);
        QTest::qWait(300);
        QCOMPARE(h.session->state(), State::Streaming);
        QVERIFY(h.errors.isEmpty());
        h.session->stop();
        QTRY_VERIFY_WITH_TIMEOUT(h.session->state() == State::Stopped, 3000);
    }

    void clipboard_device_message_emitted()
    {
        const QString dump = m_dir.filePath(QStringLiteral("control-%1.bin").arg(m_counter));
        qputenv("FAKE_SCRCPY_FLAGS", QStringLiteral("--send-clipboard abc --dump-control \"%1\"").arg(dump).toLocal8Bit());
        Harness h(SessionOptions{}, m_port);   // turnScreenOff defaults to true
        h.session->start();
        QTRY_VERIFY2_WITH_TIMEOUT(h.clipboards == QStringList{QStringLiteral("abc")}, qPrintable(h.trace()), 8000);

        h.session->sendClipboardAndPaste(QStringLiteral("hi"));
        const qint32 ctrl = proto::ameta::CtrlOn | proto::ameta::CtrlLeftOn;
        const qint32 keyV = proto::akey::A + ('V' - 'A');
        const QByteArray expected = proto::setDisplayPower(false) + proto::setClipboard(0, false, QStringLiteral("hi"))
                                    + proto::injectKeycode(proto::KeyAction::Down, keyV, 0, ctrl)
                                    + proto::injectKeycode(proto::KeyAction::Up, keyV, 0, ctrl);
        QTRY_COMPARE_WITH_TIMEOUT(readBytes(dump), expected, 3000);

        // An empty PC clipboard sends no SET_CLIPBOARD (it would clear the device's); Ctrl+V still goes.
        h.session->sendClipboardAndPaste(QString());
        const QByteArray withEmpty = expected + proto::injectKeycode(proto::KeyAction::Down, keyV, 0, ctrl)
                                     + proto::injectKeycode(proto::KeyAction::Up, keyV, 0, ctrl);
        QTRY_COMPARE_WITH_TIMEOUT(readBytes(dump).size(), withEmpty.size(), 3000);
        QTest::qWait(200);
        QCOMPARE(readBytes(dump), withEmpty);

        h.session->stop();
        QTRY_VERIFY_WITH_TIMEOUT(h.session->state() == State::Stopped, 3000);
        QVERIFY(h.errors.isEmpty());
    }

    void control_queue_drops_moves_not_downs()
    {
        net::Socket mine, peer;
        QVERIFY(socketPair(mine, peer));
        WriterThread w(std::move(mine));
        for (int i = 0; i < 100; ++i)
            w.writer->enqueue(move(i), true);
        QCOMPARE(w.writer->queuedCount(), ControlWriter::kQueueCap);
        const QByteArray down = proto::injectKeycode(proto::KeyAction::Down, proto::akey::Home, 0, 0);
        w.writer->enqueue(down, false);
        QCOMPARE(w.writer->queuedCount(), ControlWriter::kQueueCap);   // evicted the oldest move
        w.thread.start();

        bool ok = false;
        const QList<QByteArray> msgs = splitMessages(drain(peer), &ok);
        QVERIFY(ok);
        QVERIFY2(msgs.size() <= ControlWriter::kQueueCap + 1, qPrintable(QString::number(msgs.size())));
        QCOMPARE(msgs.size(), ControlWriter::kQueueCap);
        QCOMPARE(msgs.last(), down);
        QCOMPARE(touchX(msgs.first()), 41);    // moves 0..40 were dropped, oldest first
        QCOMPARE(touchX(msgs[msgs.size() - 2]), 99);
        QVERIFY(!w.done);

        w.writer->stop();
        QTRY_VERIFY_WITH_TIMEOUT(w.done, 2000);
        QVERIFY(!w.error);
        w.writer->enqueue(down, false);   // after stop(): ignored
        QCOMPARE(w.writer->queuedCount(), 0);
    }

    void control_queue_coalesces_moves_per_pointer()
    {
        net::Socket mine, peer;
        QVERIFY(socketPair(mine, peer));
        WriterThread w(std::move(mine));
        constexpr quint64 kA = 1, kB = 2;
        for (int i = 0; i < 10; ++i) {
            w.writer->enqueue(move(i, 1), true, kA);
            w.writer->enqueue(move(100 + i, 2), true, kB);
        }
        const QByteArray up = proto::injectTouch(proto::MotionAction::Up, 1, QPoint(9, 9), QSize(216, 480), 0.0f, 0, 0);
        w.writer->enqueue(up, false);
        for (int i = 0; i < 5; ++i)
            w.writer->enqueue(move(200 + i, 1), true, kA);   // after the UP: must not merge across it
        QCOMPARE(w.writer->queuedCount(), 4);
        w.thread.start();

        bool ok = false;
        const QList<QByteArray> msgs = splitMessages(drain(peer), &ok);
        QVERIFY(ok);
        QCOMPARE(msgs.size(), 4);
        QCOMPARE(touchX(msgs[0]), 9);
        QCOMPARE(touchX(msgs[1]), 109);
        QCOMPARE(msgs[2], up);
        QCOMPARE(touchX(msgs[3]), 204);
    }

    void stop_while_deploying()
    {
        Harness h(SessionOptions{}, m_port);
        h.session->start();
        QCOMPARE(h.session->state(), State::Deploying);
        QElapsedTimer timer;
        timer.start();
        h.session->stop();
        QTRY_VERIFY_WITH_TIMEOUT(h.session->state() == State::Stopped, 3000);
        QVERIFY(timer.elapsed() < 3000);
        QCOMPARE(h.states, (QList<State>{State::Deploying, State::Stopping, State::Stopped}));
        QTest::qWait(500);   // nothing arrives after the stop
        QCOMPARE(h.states.last(), State::Stopped);
        QVERIFY(h.threads().isEmpty());
        QVERIFY(h.errors.isEmpty());
        h.session->start();   // Retry works from Stopped
        QTRY_VERIFY2_WITH_TIMEOUT(h.count(State::Streaming) == 1, qPrintable(h.trace()), 8000);
    }

    void destroy_while_streaming_joins_threads()
    {
        Harness h(SessionOptions{}, m_port);
        h.session->start();
        QTRY_VERIFY2_WITH_TIMEOUT(h.count(State::Streaming) == 1, qPrintable(h.trace()), 8000);
        QList<QPointer<QThread>> watched;
        for (QThread* t : h.threads())
            watched << QPointer<QThread>(t);
        QCOMPARE(watched.size(), 4);
        QElapsedTimer timer;
        timer.start();
        h.session.reset();
        QVERIFY2(timer.elapsed() < 4000, qPrintable(QString::number(timer.elapsed())));
        for (const QPointer<QThread>& t : watched)
            QVERIFY(t.isNull());
    }

    // The destructor wakes the audio thread too: a server that keeps the audio socket open after
    // the video one closed (until it is killed) must not stall the join or leak the pipeline.
    void destroy_with_audio_joins_the_audio_thread()
    {
        qputenv("FAKE_SCRCPY_FLAGS", "--audio raw --audio-linger 8");
        SessionOptions options;
        options.audio = true;
        options.audioRaw = true;
        Harness h(options, m_port);
        h.session->start();
        QTRY_VERIFY2_WITH_TIMEOUT(h.count(State::Streaming) == 1, qPrintable(h.trace()), 8000);
        QList<QPointer<QThread>> watched;
        for (QThread* t : h.threads())
            watched << QPointer<QThread>(t);
        QCOMPARE(h.threadNames(), (QStringList{QStringLiteral("A"), QStringLiteral("C"), QStringLiteral("D"),
                                               QStringLiteral("R"), QStringLiteral("X")}));
        QElapsedTimer timer;
        timer.start();
        h.session.reset();
        const qint64 elapsed = timer.elapsed();
        QVERIFY2(!h.trace().contains(QStringLiteral("stuck")), qPrintable(h.trace()));
        // Joining is immediate; the rest is the deployer giving the server its 1 s grace period.
        QVERIFY2(elapsed < ScrcpySession::kJoinTimeoutMs, qPrintable(QString::number(elapsed)));
        for (const QPointer<QThread>& t : watched)
            QVERIFY(t.isNull());   // joined and deleted, not leaked
    }

    // A stateChanged() receiver that calls stop() synchronously must still end in Stopped with
    // every thread joined (re-entrancy in deploy/onConnected/scheduleReconnect/onFrameWake).
    void stop_from_state_change_receiver_data()
    {
        QTest::addColumn<int>("target");
        QTest::addColumn<QByteArray>("flags");
        QTest::newRow("Deploying") << int(State::Deploying) << QByteArray();
        QTest::newRow("Connecting") << int(State::Connecting) << QByteArray();
        QTest::newRow("Streaming") << int(State::Streaming) << QByteArray();
        QTest::newRow("Reconnecting") << int(State::Reconnecting) << QByteArray("--rate 10 --exit-after 20");
    }

    void stop_from_state_change_receiver()
    {
        QFETCH(int, target);
        QFETCH(QByteArray, flags);
        qputenv("FAKE_SCRCPY_FLAGS", flags);
        Harness h(SessionOptions{}, m_port);
        bool stopped = false;
        ScrcpySession* s = h.session.get();
        QObject::connect(s, &ScrcpySession::stateChanged, s, [&](State st) {
            if (int(st) == target && !stopped) {
                stopped = true;
                s->stop();
            }
        });
        s->start();
        QTRY_VERIFY2_WITH_TIMEOUT(s->state() == State::Stopped, qPrintable(h.trace()), 10000);
        QVERIFY(stopped);
        QTest::qWait(500);   // nothing starts after the stop
        QCOMPARE(s->state(), State::Stopped);
        QCOMPARE(h.states.mid(h.states.size() - 2), (QList<State>{State::Stopping, State::Stopped}));
        QCOMPARE(h.count(State::Stopped), 1);
        QVERIFY(h.threads().isEmpty());
        QVERIFY(h.errors.isEmpty());
        if (State(target) == State::Deploying)
            QCOMPARE(readLines(m_adbLog).size(), 0);   // the deployer was never started
    }

    void records_to_file()
    {
        const QString dump = m_dir.filePath(QStringLiteral("record-control-%1.bin").arg(m_counter));
        // --rate 10: the last config packet (67 of 85) is 6.7 s in, so a loaded machine still starts the recording
        // before it (the fake server ignores RESET_VIDEO: a later start would find no key frame).
        qputenv("FAKE_SCRCPY_FLAGS", QStringLiteral("--rate 10 --dump-control \"%1\"").arg(dump).toLocal8Bit());
        Harness h(SessionOptions{}, m_port);   // turnScreenOff: SET_DISPLAY_POWER(off) goes first
        QElapsedTimer clock;
        clock.start();
        h.session->start();
        QTRY_VERIFY2_WITH_TIMEOUT(h.count(State::Streaming) == 1, qPrintable(h.trace()), 8000);
        QTest::qWait(500);   // mid-stream (~packet 5 of 85): the file begins at config 67 + key 68

        const QString path = m_dir.filePath(QStringLiteral("rec-%1.mkv").arg(m_counter));
        QVERIFY(!h.session->isRecording());
        h.session->startRecording(path, Recorder::Container::Mkv);
        QVERIFY(h.session->isRecording());
        QCOMPARE(h.session->recordingPath(), path);
        QTRY_COMPARE_WITH_TIMEOUT(h.recordChanges.size(), 1, 3000);   // opened at the next packet
        QCOMPARE(h.recordChanges.first(), qMakePair(true, path));
        QVERIFY(QFile::exists(path));
        // Mid-stream: a key frame is requested at once (the real server restarts its encoder).
        QTRY_COMPARE_WITH_TIMEOUT(readBytes(dump), proto::setDisplayPower(false) + proto::resetVideo(), 3000);

        // The fixture is over after ~8.5 s; the stream then idles, and stop closes the file anyway.
        while (clock.elapsed() < 9500)
            QTest::qWait(50);
        h.session->stopRecording();
        QVERIFY(!h.session->isRecording());
        QCOMPARE(h.recordChanges.size(), 2);
        QCOMPARE(h.recordChanges.last(), qMakePair(false, path));
        QVERIFY2(h.recordFailures.isEmpty(), qPrintable(h.recordFailures.join(QLatin1Char('\n'))));
        QVERIFY2(countContaining(h.logs, QStringLiteral("recording saved → %1 (").arg(QDir::toNativeSeparators(path))) == 1,
                 qPrintable(h.trace()));
        const int packets = probePackets(path);
        QVERIFY2(packets >= 10, qPrintable(QString::number(packets)));
        QCOMPARE(h.session->state(), State::Streaming);   // mirroring goes on

        h.session->stopRecording();   // no-op
        QCOMPARE(h.recordChanges.size(), 2);
        h.session->stop();
        QTRY_VERIFY_WITH_TIMEOUT(h.session->state() == State::Stopped, 3000);
        QCOMPARE(h.recordChanges.size(), 2);
        QVERIFY(h.errors.isEmpty());
    }

    // An idle view-only stream sends no packet after the start: the file never opens. The user is
    // told on stop, as when no key frame arrived.
    void record_on_an_idle_view_only_stream_reports_nothing_recorded()
    {
        qputenv("FAKE_SCRCPY_FLAGS", "--rate 200");
        SessionOptions options;
        options.viewOnly = true;
        Harness h(options, m_port);
        h.session->start();
        QTRY_VERIFY2_WITH_TIMEOUT(h.count(State::Streaming) == 1, qPrintable(h.trace()), 8000);
        QTest::qWait(1500);   // the 85-packet fixture is over: idle
        const QString path = m_dir.filePath(QStringLiteral("idle-%1.mkv").arg(m_counter));
        h.session->startRecording(path, Recorder::Container::Mkv);
        QTest::qWait(200);
        h.session->stopRecording();
        QVERIFY(!QFile::exists(path));
        QCOMPARE(h.recordFailures.size(), 1);
        QVERIFY2(h.recordFailures.first().contains(QStringLiteral("nothing was recorded")), qPrintable(h.recordFailures.first()));
        QCOMPARE(h.recordChanges, (QList<QPair<bool, QString>>{qMakePair(false, path)}));
    }

    void reconnect_rolls_record_file()
    {
        qputenv("FAKE_SCRCPY_FLAGS", "--rate 10 --exit-after 20");
        Harness h(SessionOptions{}, m_port);
        h.session->start();
        QTRY_VERIFY2_WITH_TIMEOUT(h.count(State::Streaming) == 1, qPrintable(h.trace()), 8000);
        const QString base = m_dir.filePath(QStringLiteral("roll-%1.mkv").arg(m_counter));
        const QString second = m_dir.filePath(QStringLiteral("roll-%1-reconnect1.mkv").arg(m_counter));
        QCOMPARE(Recorder::pathForAttempt(base, 1), second);
        h.session->startRecording(base, Recorder::Container::Mkv);

        QTRY_VERIFY2_WITH_TIMEOUT(h.count(State::Reconnecting) == 1, qPrintable(h.trace()), 8000);
        // The stream end closed the first file before R ended (config 13 + key 14 .. packet 19).
        QTRY_VERIFY2_WITH_TIMEOUT(countContaining(h.logs, QStringLiteral("recording saved → %1 (").arg(QDir::toNativeSeparators(base))) == 1,
                                  qPrintable(h.trace()), 3000);
        QVERIFY(h.session->isRecording());   // across the reconnect
        const int first = probePackets(base);
        QVERIFY2(first >= 3, qPrintable(QString::number(first)));

        QTRY_VERIFY2_WITH_TIMEOUT(h.count(State::Streaming) == 2, qPrintable(h.trace()), 10000);
        QCOMPARE(h.session->recordingPath(), second);
        QTRY_VERIFY_WITH_TIMEOUT(h.recordChanges.contains(qMakePair(true, second)), 3000);
        QCOMPARE(h.recordChanges.first(), qMakePair(true, base));
        QTest::qWait(800);   // a few packets of the second connection (it dies again after 2 s)

        // A session stop finishes the open file too.
        h.session->stop();
        QTRY_VERIFY_WITH_TIMEOUT(h.session->state() == State::Stopped, 4000);
        QVERIFY(!h.session->isRecording());
        QCOMPARE(h.recordChanges.last().first, false);
        QVERIFY2(h.recordFailures.isEmpty(), qPrintable(h.recordFailures.join(QLatin1Char('\n'))));
        QVERIFY2(countContaining(h.logs, QStringLiteral("recording saved → %1 (").arg(QDir::toNativeSeparators(second))) == 1,
                 qPrintable(h.trace()));
        const int packets = probePackets(second);
        QVERIFY2(packets >= 3, qPrintable(QString::number(packets)));
    }

    void record_open_failure_emits_signal()
    {
        Harness h(SessionOptions{}, m_port);
        h.session->start();
        QTRY_VERIFY2_WITH_TIMEOUT(h.count(State::Streaming) == 1, qPrintable(h.trace()), 8000);
        const QString bad = m_dir.filePath(QStringLiteral("missing-dir-%1/x.mkv").arg(m_counter));
        h.session->startRecording(bad, Recorder::Container::Mkv);
        QTRY_COMPARE_WITH_TIMEOUT(h.recordFailures.size(), 1, 3000);
        QVERIFY2(h.recordFailures.first().contains(QDir::toNativeSeparators(bad)), qPrintable(h.recordFailures.first()));
        QVERIFY(!h.session->isRecording());
        QCOMPARE(h.recordChanges, (QList<QPair<bool, QString>>{qMakePair(false, bad)}));
        QVERIFY(countContaining(h.logs, QStringLiteral("recording failed: ")) == 1);
        QTest::qWait(300);
        QCOMPARE(h.session->state(), State::Streaming);   // mirroring goes on
        QVERIFY(h.errors.isEmpty());

        h.session->stop();
        QTRY_VERIFY_WITH_TIMEOUT(h.session->state() == State::Stopped, 3000);
        h.session->startRecording(m_dir.filePath(QStringLiteral("late.mkv")), Recorder::Container::Mkv);
        QCOMPARE(h.recordFailures.size(), 2);   // not running: refused at once
        QVERIFY(!h.session->isRecording());
    }

    void deploy_failure_is_terminal()
    {
        qputenv("FAKE_ADB_SCENARIO", "pushfail");
        Harness h(SessionOptions{}, m_port);
        h.session->start();
        QTRY_VERIFY_WITH_TIMEOUT(h.session->state() == State::Stopped, 5000);
        QCOMPARE(h.errors.size(), 1);
        QVERIFY2(h.errors.first().contains(QStringLiteral("push")), qPrintable(h.errors.first()));
        QCOMPARE(h.count(State::Reconnecting), 0);
    }
};

QTEST_GUILESS_MAIN(ScrcpySessionTest)
#include "scrcpy_session_test.moc"
