#include "sp/session/ScrcpySession.h"

#include "sp/IVideoSurface.h"
#include "sp/adb/AdbClient.h"
#include "sp/audio/AudioDecoder.h"
#include "sp/audio/AudioStreamReader.h"
#include "sp/protocol/ControlMessage.h"
#include "sp/protocol/FrameHeader.h"
#include "sp/session/ControlWriter.h"
#include "sp/session/DeviceMessageReader.h"
#include "sp/session/ServerDeployer.h"
#include "sp/video/Decoder.h"
#include "sp/video/FrameMailbox.h"
#include "sp/video/VideoStreamReader.h"

#include <QDeadlineTimer>
#include <QDir>
#include <QElapsedTimer>
#include <QMetaEnum>
#include <QMutex>
#include <QMutexLocker>
#include <QThread>

#include <atomic>
#include <optional>
#include <utility>

namespace sp {

namespace {

QString stateName(ScrcpySession::State s)
{
    return QString::fromLatin1(QMetaEnum::fromType<ScrcpySession::State>().valueToKey(int(s)));
}

// VideoStreamReader end reasons that a fresh deploy would reproduce identically: never retried.
bool isPermanentStreamError(const QString& reason)
{
    return reason == QLatin1String("video disabled by device") || reason == QLatin1String("device configuration error")
        || reason.startsWith(QLatin1String("unsupported codec")) || reason.startsWith(QLatin1String("invalid packet size"));
}

// Join bound once the join timer has expired: the threads are stuck, do not block the GUI again.
constexpr int kStuckJoinMs = 50;
// How long a server exit waits for the video reader's own end-of-stream report (onServerExited).
constexpr int kServerExitGraceMs = 250;
constexpr int kDecodeErrorLogIntervalMs = 1000;

QString sizeText(qint64 bytes)
{
    if (bytes < 1024 * 1024)
        return QStringLiteral("%1 KiB").arg(double(bytes) / 1024.0, 0, 'f', 1);
    return QStringLiteral("%1 MiB").arg(double(bytes) / (1024.0 * 1024.0), 0, 'f', 1);
}

// For the "recording saved" line: what became of the sound.
QString audioText(const Recorder& rec)
{
    if (rec.hasAudio())
        return QStringLiteral(", audio: %1 packets").arg(rec.audioPacketsWritten());
    return rec.audioNote().isEmpty() ? QString() : QStringLiteral(", no audio: %1").arg(rec.audioNote());
}

} // namespace

// One connection: the R/D/C/X threads, their workers and the mailbox. Created in onConnected(),
// deleted by releasePipeline() only after every thread has been joined (or leaked if one hangs).
struct ScrcpySession::Pipeline
{
    quint64 generation = 0;
    QThread* r = nullptr;
    QThread* d = nullptr;
    QThread* c = nullptr;
    QThread* x = nullptr;
    QThread* a = nullptr;
    AudioStreamReader* audioReader = nullptr;      // lives on A; owns the audio socket
    VideoStreamReader* reader = nullptr;           // lives on R
    QObject* decodeContext = nullptr;              // lives on D (with the stats timer); deleted there at D's end
    ControlWriter* writer = nullptr;               // lives on C; owns the control socket X reads from
    DeviceMessageReader* deviceReader = nullptr;   // lives on X
    FrameMailbox mailbox;
    int threadCount = 0;
    int finishedCount = 0;    // QThread::finished seen on the GUI thread
    bool inputEnabled = false;   // GUI thread
    std::atomic<bool> discard{false};   // set at teardown: D stops decoding queued packets

    // D posts to the session only through post(); an orphaned pipeline (destructor timeout) has
    // the outlet cleared under the mutex, so a late post can never reach a destroyed session.
    QMutex outletMutex;
    ScrcpySession* outlet = nullptr;

    template <class F>
    void post(F&& f)
    {
        QMutexLocker lock(&outletMutex);
        if (outlet)
            QMetaObject::invokeMethod(outlet, std::forward<F>(f), Qt::QueuedConnection);
    }

    // D thread only.
    Decoder decoder;
    bool decoderOpen = false;
    QSize frameSize;
    int decodeErrors = 0;          // consecutive
    int errorsSinceLog = 0;        // decode-error log lines are rate-limited
    int flushesSinceLog = 0;
    QElapsedTimer errorLogClock;   // invalid until the first logged error
    quint64 frames = 0;
    quint64 statFrames = 0;
    quint64 statBytes = 0;
    int statSkipped = 0;
    QElapsedTimer statClock;

    // Recording, all under recordMutex: R writes; the GUI thread queues starts and closes on stop.
    struct RecordStart {
        QString path;
        Recorder::Container container = Recorder::Container::Mkv;
        QSize size;   // invalid: the codec meta size
    };
    QMutex recordMutex;
    std::optional<RecordStart> recordStart;   // applied by R at the next packet
    std::unique_ptr<Recorder> recorder;
    quint32 codecId = 0;           // from R's codecMeta
    QSize metaSize;
    proto::Packet lastConfig;      // the latest config packet: a mid-stream file begins with it
    // The audio stream as a recorder needs it (A sets these): expected from the start when there
    // is an audio socket, known once the codec (and Opus's config) arrived or audio ended.
    bool audioExpected = false;
    bool audioKnown = false;
    quint32 audioCodec = 0;        // 0: no audio after all
    QByteArray audioExtradata;
    bool sawMedia = false;         // a non-config packet went by: a later file needs a key frame

    QList<QThread*> threads() const
    {
        QList<QThread*> list;
        for (QThread* t : {d, c, x, a, r})
            if (t)
                list << t;
        return list;
    }

    // Only after every thread has been joined. X reads the writer's socket: X goes first.
    ~Pipeline()
    {
        recorder.reset();   // normally closed by R already (closeRecorderOnReader)
        delete deviceReader;
        delete writer;   // closes the control socket
        delete audioReader;
        delete reader;   // closes the video socket
        for (QThread* t : threads())
            delete t;
    }
};

ScrcpySession::ScrcpySession(AdbClient* adb, QString serial, SessionOptions options, QString serverJarPath,
                             QObject* parent)
    : QObject(parent)
    , m_serial(std::move(serial))
    , m_options(std::move(options))
    , m_jarPath(std::move(serverJarPath))
    , m_deployer(std::make_unique<ServerDeployer>(adb, m_serial, m_jarPath))
{
    qRegisterMetaType<sp::ScrcpySession::State>();
    qRegisterMetaType<sp::ScrcpySession::Stats>();

    connect(m_deployer.get(), &ServerDeployer::log, this, &ScrcpySession::log);
    connect(m_deployer.get(), &ServerDeployer::serverOutput, this, &ScrcpySession::log);
    connect(m_deployer.get(), &ServerDeployer::connected, this, [this](ServerSockets& s) { onConnected(s); },
            Qt::DirectConnection);
    connect(m_deployer.get(), &ServerDeployer::failed, this, &ScrcpySession::onDeployFailed);
    connect(m_deployer.get(), &ServerDeployer::serverExited, this, &ScrcpySession::onServerExited);

    m_reconnectTimer.setSingleShot(true);
    m_reconnectTimer.setInterval(kReconnectDelayMs);
    connect(&m_reconnectTimer, &QTimer::timeout, this, [this] {
        if (m_state == State::Reconnecting && !m_userStopped)
            deploy();
    });
    m_joinTimer.setSingleShot(true);
    m_joinTimer.setInterval(kJoinTimeoutMs);
    connect(&m_joinTimer, &QTimer::timeout, this, [this] {
        emit log(QStringLiteral("threads did not finish within %1 ms").arg(kJoinTimeoutMs));
        finishTeardown(kStuckJoinMs);
    });
    m_stableTimer.setSingleShot(true);
    m_stableTimer.setInterval(kStableStreamMs);
    connect(&m_stableTimer, &QTimer::timeout, this, [this] { m_attempt = 0; });
    if (m_options.audio && !AudioDecoder::available(proto::kCodecOpus))
        m_options.audioRaw = true;   // nothing here decodes Opus: ask for uncompressed sound
}

ScrcpySession::~ScrcpySession()
{
    m_userStopped = true;
    m_reconnectTimer.stop();
    m_joinTimer.stop();
    m_stableTimer.stop();
    if (m_pipeline) {
        Pipeline& p = *m_pipeline;
        p.inputEnabled = false;
        p.discard = true;
        if (p.deviceReader)
            p.deviceReader->stop();   // X first: its stop flag is set before the shared socket closes
        if (p.writer)
            p.writer->stop();
        if (p.audioReader)
            p.audioReader->stop();   // the server keeps its audio socket open until it is killed below
        p.reader->stop();
        p.d->quit();
        releasePipeline(kJoinTimeoutMs);
    }
    m_surface = nullptr;
    disconnect(m_deployer.get(), nullptr, this, nullptr);
    m_deployer->stop();
}

void ScrcpySession::start()
{
    if (m_state != State::Idle && m_state != State::Stopped)
        return;
    m_userStopped = false;
    m_reconnectAfterTeardown = false;
    m_attempt = 0;
    deploy();
}

void ScrcpySession::stop()
{
    if (m_state == State::Idle || m_state == State::Stopping || m_state == State::Stopped)
        return;
    m_userStopped = true;
    m_reconnectAfterTeardown = false;
    m_reconnectTimer.stop();
    m_stableTimer.stop();
    setState(State::Stopping);
    if (m_pipeline) {
        if (!m_tearingDown)
            beginTeardown();
        return;   // afterTeardown() reports Stopped
    }
    // Deploying or waiting to reconnect: no threads, only the deployer (synchronous, bounded).
    m_deployer->stop();
    QTimer::singleShot(0, this, [this] {
        if (m_state == State::Stopping && !m_pipeline) {
            endRecording();
            setState(State::Stopped);
        }
    });
}

void ScrcpySession::setPortRange(int first, int last)
{
    m_deployer->setPortRange(first, last);
}

ScrcpySession::State ScrcpySession::state() const { return m_state; }
QString ScrcpySession::serial() const { return m_serial; }
QString ScrcpySession::deviceName() const { return m_deviceName; }
QSize ScrcpySession::videoSize() const { return m_videoSize; }
SessionOptions ScrcpySession::options() const { return m_options; }
int ScrcpySession::attempt() const { return m_attempt; }
ScrcpySession::Stats ScrcpySession::stats() const { return m_stats; }
bool ScrcpySession::isRecording() const { return m_recording; }
QString ScrcpySession::recordingPath() const { return m_recordPath; }
VideoFrame ScrcpySession::lastFrame() const { return m_lastFrame; }

void ScrcpySession::attachSurface(IVideoSurface* surface)
{
    m_surface = surface;
    if (!m_surface)
        return;
    if (m_pipeline)
        if (std::optional<VideoFrame> f = m_pipeline->mailbox.take())
            m_lastFrame = std::move(*f);
    if (m_lastFrame.isValid())
        m_surface->present(m_lastFrame);
}

void ScrcpySession::detachSurface()
{
    m_surface = nullptr;
}

void ScrcpySession::presentLatest()
{
    if (!m_pipeline)
        return;
    std::optional<VideoFrame> f = m_pipeline->mailbox.take();
    if (!f)
        return;
    m_lastFrame = std::move(*f);
    if (m_surface)
        m_surface->present(m_lastFrame);
}

void ScrcpySession::sendControl(const QByteArray& msg, bool droppable, quint64 coalesceKey)
{
    if (!m_pipeline || !m_pipeline->writer || !m_pipeline->inputEnabled)
        return;
    m_pipeline->writer->enqueue(msg, droppable, coalesceKey);
}

void ScrcpySession::requestKeyFrame()
{
    // Not input: it goes out even while input is disabled (a recording start depends on it).
    if (m_pipeline && m_pipeline->writer)
        m_pipeline->writer->enqueue(proto::resetVideo(), false, 0);
}

bool ScrcpySession::usesHidKeyboard() const
{
    return m_options.keyboard == SessionOptions::Keyboard::Uhid && !m_options.viewOnly;
}

void ScrcpySession::sendHidKey(quint8 usage, bool down)
{
    if (!usesHidKeyboard() || !m_pipeline || !m_pipeline->writer || !m_pipeline->inputEnabled)
        return;
    if (m_hid.set(usage, down))   // a key state must not be lost: not droppable
        m_pipeline->writer->enqueue(proto::uhidInput(HidKeyboard::kId, m_hid.report()), false, 0);
}

void ScrcpySession::releaseHidKeys()
{
    const bool any = m_hid.releaseAll();
    if (any && usesHidKeyboard() && m_pipeline && m_pipeline->writer)
        m_pipeline->writer->enqueue(proto::uhidInput(HidKeyboard::kId, m_hid.report()), false, 0);
}

void ScrcpySession::setDisplayPower(bool on)
{
    sendControl(proto::setDisplayPower(on));
}

void ScrcpySession::sendClipboardAndPaste(const QString& text)
{
    constexpr qint32 kKeyV = proto::akey::A + ('V' - 'A');
    constexpr qint32 kCtrl = proto::ameta::CtrlOn | proto::ameta::CtrlLeftOn;
    if (!text.isEmpty())   // an empty PC clipboard must not wipe the device's: Ctrl+V then pastes what it has
        sendControl(proto::setClipboard(0, false, text));
    sendControl(proto::injectKeycode(proto::KeyAction::Down, kKeyV, 0, kCtrl));
    sendControl(proto::injectKeycode(proto::KeyAction::Up, kKeyV, 0, kCtrl));
}

void ScrcpySession::setState(State s)
{
    if (m_state == s)
        return;
    m_state = s;
    emit log(QStringLiteral("state: %1").arg(stateName(s)));
    if (m_state != s)
        return;   // a log() receiver changed the state (e.g. stop()): do not report a stale one
    emit stateChanged(s);
}

void ScrcpySession::deploy()
{
    setState(State::Deploying);
    if (m_state != State::Deploying || m_userStopped)
        return;   // a stateChanged() receiver called stop()
    m_deployer->start(m_options);
}

void ScrcpySession::onConnected(ServerSockets& sockets)
{
    if (m_state != State::Deploying || m_userStopped || m_pipeline)
        return;   // the sockets close when the deployer's copy goes away
    auto pipeline = std::make_unique<Pipeline>();
    Pipeline* p = pipeline.get();
    p->generation = ++m_generation;
    p->outlet = this;
    const quint64 gen = p->generation;

    // R: the video socket.
    p->reader = new VideoStreamReader(std::move(sockets.video));
    p->r = new QThread(this);
    p->r->setObjectName(QStringLiteral("R"));
    p->reader->moveToThread(p->r);
    connect(p->r, &QThread::started, p->reader, &VideoStreamReader::run);
    connect(p->reader, &VideoStreamReader::finished, p->r, &QThread::quit, Qt::DirectConnection);
    connect(p->reader, &VideoStreamReader::finished, this,
            [this, gen](bool error, const QString& reason) { onStreamEnded(gen, error, reason); }, Qt::QueuedConnection);
    // Recording runs on R itself (direct connections; R has no event loop while run() reads).
    connect(p->reader, &VideoStreamReader::codecMeta, p->reader, [p](proto::CodecMeta meta) {
        QMutexLocker lock(&p->recordMutex);
        p->codecId = meta.codecId;
        p->metaSize = QSize(int(meta.width), int(meta.height));
    }, Qt::DirectConnection);
    connect(p->reader, &VideoStreamReader::rawPacket, p->reader,
            [this, p](const proto::Packet& raw) { recordOnReader(this, p, raw); }, Qt::DirectConnection);
    connect(p->reader, &VideoStreamReader::finished, p->reader, [this, p] { closeRecorderOnReader(this, p); },
            Qt::DirectConnection);   // before R ends: the file is complete once R is joined

    // D: its event loop is the packet queue.
    p->d = new QThread(this);
    p->d->setObjectName(QStringLiteral("D"));
    p->decodeContext = new QObject;
    auto* statsTimer = new QTimer(p->decodeContext);
    statsTimer->setInterval(kStatsIntervalMs);
    p->decodeContext->moveToThread(p->d);   // with its child timer
    connect(p->d, &QThread::started, statsTimer, [p, statsTimer] {
        p->statClock.start();
        statsTimer->start();
    });
    connect(p->d, &QThread::finished, p->decodeContext, &QObject::deleteLater);
    connect(p->reader, &VideoStreamReader::finished, p->d, &QThread::quit, Qt::DirectConnection);

    // D touches the session only through p->post(): an orphaned pipeline's D (stuck, e.g. in a GPU
    // driver while opening the decoder) may outlive the session, so copy what it needs.
    const bool hwDecode = m_options.hwDecode;
    connect(p->reader, &VideoStreamReader::codecMeta, p->decodeContext, [this, p, gen, hwDecode](proto::CodecMeta meta) {
        const QSize size(int(meta.width), int(meta.height));
        p->post([this, gen, size, codec = meta.codecId] {
            emit log(QStringLiteral("video: %1 %2x%3").arg(proto::codecName(codec)).arg(size.width()).arg(size.height()));
            onCodecMeta(gen, size);
        });
        QString error;
        p->decoderOpen = p->decoder.open(meta.codecId, size, &error, hwDecode);
        if (!p->decoderOpen) {
            p->post([this, gen, error] { onDecoderFailed(gen, error); });
        } else if (hwDecode) {
            const QString hw = p->decoder.hardwareName();
            p->post([this, gen, hw] {
                if (gen == m_generation)
                    emit log(hw.isEmpty() ? QStringLiteral("decoder: no hardware decoder here, using software")
                                          : QStringLiteral("decoder: hardware (%1)").arg(hw));
            });
        }
    }, Qt::QueuedConnection);

    connect(p->reader, &VideoStreamReader::packet, p->decodeContext, [this, p, gen](const proto::Packet& packet) {
        if (p->discard.load() || !p->decoderOpen)
            return;
        const auto onFrame = [this, p, gen](const VideoFrame& frame) {
            ++p->frames;
            if (frame.size() != p->frameSize) {
                p->frameSize = frame.size();
                p->post([this, gen, size = p->frameSize] { onFrameSize(gen, size); });
            }
            if (p->mailbox.push(frame))   // only when the GUI is not already scheduled
                p->post([this, gen] { onFrameWake(gen); });
        };
        QString error;
        if (p->decoder.decode(packet, onFrame, &error)) {
            p->decodeErrors = 0;
            return;
        }
        if (++p->decodeErrors >= kMaxDecodeErrors) {
            p->decodeErrors = 0;
            p->decoder.flush();
            if (p->writer)
                p->writer->enqueue(proto::resetVideo(), false);   // thread-safe
            ++p->flushesSinceLog;
        }
        ++p->errorsSinceLog;
        if (p->errorLogClock.isValid() && p->errorLogClock.elapsed() < kDecodeErrorLogIntervalMs)
            return;   // counted; reported with the next line
        p->errorLogClock.start();
        const int errors = std::exchange(p->errorsSinceLog, 0);
        const int flushes = std::exchange(p->flushesSinceLog, 0);
        p->post([this, gen, error, errors, flushes] {
            if (gen != m_generation)
                return;
            QString line = QStringLiteral("decode error: %1").arg(error);
            if (errors > 1)
                line += QStringLiteral(" (%1 errors since the last report)").arg(errors);
            if (flushes > 0)
                line += QStringLiteral("; decoder flushed and key frame requested %1x").arg(flushes);
            emit log(line);
        });
    }, Qt::QueuedConnection);

    connect(statsTimer, &QTimer::timeout, p->decodeContext, [this, p, gen] {
        const qint64 ms = p->statClock.restart();
        if (ms <= 0)
            return;
        const quint64 bytes = p->reader->bytesReceived();
        const int skipped = p->mailbox.skipped();
        Stats st;
        st.fps = double(p->frames - p->statFrames) * 1000.0 / double(ms);
        st.mbps = double(bytes - p->statBytes) * 8.0 / (double(ms) * 1000.0);
        st.skippedFrames = skipped - p->statSkipped;
        st.size = p->frameSize;
        p->statFrames = p->frames;
        p->statBytes = bytes;
        p->statSkipped = skipped;
        p->post([this, gen, st] { onStats(gen, st); });
    });

    // C and X: the control socket (closed in view-only mode).
    if (!m_options.viewOnly && sockets.control.isOpen()) {
        p->writer = new ControlWriter(std::move(sockets.control));
        p->c = new QThread(this);
        p->c->setObjectName(QStringLiteral("C"));
        p->writer->moveToThread(p->c);
        connect(p->c, &QThread::started, p->writer, &ControlWriter::run);
        connect(p->writer, &ControlWriter::finished, p->c, &QThread::quit, Qt::DirectConnection);
        connect(p->writer, &ControlWriter::finished, this, [this](bool error) {
            if (error && !m_tearingDown)
                emit log(QStringLiteral("control: send failed"));
        }, Qt::QueuedConnection);

        p->deviceReader = new DeviceMessageReader(p->writer->socket());
        p->x = new QThread(this);
        p->x->setObjectName(QStringLiteral("X"));
        p->deviceReader->moveToThread(p->x);
        connect(p->x, &QThread::started, p->deviceReader, &DeviceMessageReader::run);
        connect(p->deviceReader, &DeviceMessageReader::finished, p->x, &QThread::quit, Qt::DirectConnection);
        connect(p->deviceReader, &DeviceMessageReader::finished, this, [this](bool error) {
            if (error && !m_tearingDown)
                emit log(QStringLiteral("device messages: read failed"));
        }, Qt::QueuedConnection);
        connect(p->deviceReader, &DeviceMessageReader::clipboard, this, [this, gen](const QString& text) {
            if (gen == m_generation)
                emit clipboardReceived(text);
        }, Qt::QueuedConnection);
    }

    // A: the audio socket. Its end never ends the session: the mirror carries on without sound.
    if (sockets.audio.isOpen()) {
        p->audioReader = new AudioStreamReader(std::move(sockets.audio));
        p->audioExpected = true;
        // Recording runs on A itself, like the video on R.
        connect(p->audioReader, &AudioStreamReader::streamInfo, p->audioReader,
                [this, p](quint32 codecId, const QByteArray& extradata) { audioInfoOnReader(this, p, codecId, extradata); },
                Qt::DirectConnection);
        connect(p->audioReader, &AudioStreamReader::packet, p->audioReader,
                [this, p](const proto::Packet& raw) { recordAudioOnReader(this, p, raw); }, Qt::DirectConnection);
        connect(p->audioReader, &AudioStreamReader::finished, p->audioReader,
                [this, p] { audioInfoOnReader(this, p, 0, {}); }, Qt::DirectConnection);   // no audio, if it never said
        p->a = new QThread(this);
        p->a->setObjectName(QStringLiteral("A"));
        p->audioReader->moveToThread(p->a);
        connect(p->a, &QThread::started, p->audioReader, &AudioStreamReader::run);
        connect(p->audioReader, &AudioStreamReader::finished, p->a, &QThread::quit, Qt::DirectConnection);
        connect(p->audioReader, &AudioStreamReader::started, this, [this, gen] {
            if (gen != m_generation)
                return;
            emit log(QStringLiteral("audio: %1, %2 Hz, %3 channels")
                         .arg(m_options.audioRaw ? QStringLiteral("uncompressed") : QStringLiteral("opus"))
                         .arg(AudioStreamReader::kSampleRate).arg(AudioStreamReader::kChannels));
            emit audioStarted(AudioStreamReader::kSampleRate, AudioStreamReader::kChannels);
        }, Qt::QueuedConnection);
        connect(p->audioReader, &AudioStreamReader::pcm, this, [this, gen](const QByteArray& data) {
            if (gen == m_generation && !m_tearingDown)
                emit audioData(data);
        }, Qt::QueuedConnection);
        connect(p->audioReader, &AudioStreamReader::finished, this, [this, gen](bool error, const QString& reason) {
            if (gen != m_generation)
                return;
            // A lost connection is the session ending (R reports it); only a device-side refusal is news.
            const bool ordinary = m_tearingDown || reason == QLatin1String("stopped") || reason == QLatin1String("connection closed");
            if (!ordinary)
                emit log(QStringLiteral("%1: %2").arg(error ? QStringLiteral("audio error") : QStringLiteral("audio"), reason));
            emit audioStopped(ordinary ? QString() : reason);
        }, Qt::QueuedConnection);
    }

    if (m_recording)
        queueRecordFile(*p, QSize());   // a new connection: base, then -reconnect1, -reconnect2...

    const QList<QThread*> threads = p->threads();
    p->threadCount = int(threads.size());
    for (QThread* t : threads)
        connect(t, &QThread::finished, this, [this, gen] { onThreadFinished(gen); }, Qt::QueuedConnection);

    m_pipeline = std::move(pipeline);
    // D first: R may finish (and quit D) at once, and a quit() before start() would be lost.
    p->d->start();
    if (p->c) {
        p->c->start();
        p->x->start();
    }
    if (p->a)
        p->a->start();
    p->r->start();
    p->inputEnabled = true;

    // Only now emit: a receiver that calls stop() finds the pipeline installed and tears it down.
    if (sockets.deviceName != m_deviceName) {
        m_deviceName = sockets.deviceName;
        emit deviceNameChanged(m_deviceName);
        if (m_userStopped)
            return;
    }
    setState(State::Connecting);
    if (m_userStopped || m_state != State::Connecting)
        return;
    if (m_options.turnScreenOff)
        setDisplayPower(false);   // PROTO §E.11, client-side --turn-screen-off
    m_hid = HidKeyboard();
    if (usesHidKeyboard() && m_pipeline && m_pipeline->writer) {
        // Vendor/product 0 and no name: the server defaults, as stock scrcpy. Never droppable.
        m_pipeline->writer->enqueue(proto::uhidCreate(HidKeyboard::kId, 0, 0, {}, HidKeyboard::reportDescriptor()), false, 0);
        emit log(QStringLiteral("keyboard: UHID (set its layout on the device under Physical keyboard)"));
    }
}

void ScrcpySession::onDeployFailed(const QString& reason)
{
    emit log(QStringLiteral("deploy failed: %1").arg(reason));
    if (m_userStopped || m_state != State::Deploying)
        return;
    if (m_attempt > 0) {   // a failed reconnect attempt: try the next one, if any
        if (m_options.autoReconnect && m_attempt < kMaxReconnectAttempts) {
            scheduleReconnect();
            return;
        }
        endTerminally(QStringLiteral("reconnect failed after %1 attempts: %2").arg(m_attempt).arg(reason));
        return;
    }
    endTerminally(reason);
}

void ScrcpySession::onServerExited(int exitCode)
{
    emit log(QStringLiteral("server exited with code %1").arg(exitCode));
    // R reports why the stream ended ("video disabled by device", ...) through a queued signal that can
    // land after this one. Give it a moment: a permanent error must not be taken for a reconnectable
    // exit. Whichever arrives first wins; the later report finds the teardown running and returns.
    const quint64 gen = m_generation;
    QTimer::singleShot(kServerExitGraceMs, this, [this, gen, exitCode] {
        onStreamEnded(gen, true, QStringLiteral("server exited with code %1").arg(exitCode));
    });
}

void ScrcpySession::onStreamEnded(quint64 generation, bool error, const QString& reason)
{
    if (generation != m_generation || !m_pipeline || m_tearingDown || m_userStopped)
        return;   // a user stop (R ends "stopped"), or the second report of the same end
    emit log(QStringLiteral("stream ended: %1").arg(reason));
    if (m_userStopped || m_tearingDown)
        return;   // a log() receiver called stop()
    m_stableTimer.stop();
    const QString why = error ? reason : QStringLiteral("connection closed");
    if (isPermanentStreamError(reason))
        endTerminally(why);   // a fresh deploy would fail identically
    else if (m_options.autoReconnect && m_attempt < kMaxReconnectAttempts)
        scheduleReconnect();
    else if (m_options.autoReconnect)
        endTerminally(QStringLiteral("reconnect failed after %1 attempts: %2").arg(m_attempt).arg(why));
    else
        endTerminally(why);
}

void ScrcpySession::scheduleReconnect()
{
    if (m_userStopped)
        return;
    ++m_attempt;
    setState(State::Reconnecting);
    if (m_userStopped)
        return;   // a stateChanged() receiver called stop(): it owns the teardown now
    emit log(QStringLiteral("reconnecting in %1 s (attempt %2/%3)")
                 .arg(kReconnectDelayMs / 1000)
                 .arg(m_attempt)
                 .arg(kMaxReconnectAttempts));
    if (m_userStopped)
        return;
    if (m_pipeline) {
        m_reconnectAfterTeardown = true;
        beginTeardown();   // afterTeardown() starts the delay
    } else {
        m_deployer->stop();
        m_reconnectTimer.start();
    }
}

void ScrcpySession::endTerminally(const QString& reason)
{
    emit log(QStringLiteral("error: %1").arg(reason));
    emit errorOccurred(reason);
    stop();
}

void ScrcpySession::beginTeardown()
{
    if (!m_pipeline || m_tearingDown)
        return;
    Pipeline& p = *m_pipeline;
    m_tearingDown = true;
    p.inputEnabled = false;   // 1. no more input
    p.discard = true;
    // 2. control.shutdown(): X first, so its stop flag is set before the shared socket closes
    //    under its recvSome (no spurious finished(true)); the second shutdown() wakes C.
    if (p.deviceReader)
        p.deviceReader->stop();
    if (p.writer)
        p.writer->stop();
    if (p.audioReader)
        p.audioReader->stop();
    p.reader->stop();          //    video.shutdown(): wakes R, whose finished() also quits D
    p.d->quit();
    // 3. wait for every thread's finished(), bounded.
    if (p.finishedCount >= p.threadCount) {
        const quint64 gen = p.generation;
        QTimer::singleShot(0, this, [this, gen] {
            if (m_pipeline && m_pipeline->generation == gen)
                finishTeardown(kJoinTimeoutMs);
        });
    } else {
        m_joinTimer.start();
    }
}

void ScrcpySession::onThreadFinished(quint64 generation)
{
    if (!m_pipeline || m_pipeline->generation != generation)
        return;
    ++m_pipeline->finishedCount;
    if (m_tearingDown && m_pipeline->finishedCount >= m_pipeline->threadCount)
        finishTeardown(kJoinTimeoutMs);   // all reported finished(): the waits return at once
}

void ScrcpySession::finishTeardown(int joinMs)
{
    if (!m_tearingDown || !m_pipeline)
        return;
    m_joinTimer.stop();
    releasePipeline(joinMs);   // 4. joined -> mailbox and workers (sockets) gone
    m_tearingDown = false;
    afterTeardown();
}

void ScrcpySession::releasePipeline(int joinMs)
{
    Pipeline* p = m_pipeline.get();
    // One deadline for all threads. After every finished() (normal teardown) the waits return at
    // once; the destructor passes kJoinTimeoutMs (its only bound); the join-timer path passes
    // kStuckJoinMs, since it already waited kJoinTimeoutMs without blocking the GUI.
    QDeadlineTimer deadline(joinMs);
    bool joined = true;
    for (QThread* t : p->threads())
        joined = t->wait(deadline) && joined;
    if (joined) {
        m_pipeline.reset();
        return;
    }
    // A thread is stuck: never destroy what it may still touch. Cut it off from the session
    // and leak the pipeline (it cannot reach the session any more).
    emit log(QStringLiteral("a session thread is stuck; leaking it"));
    {
        QMutexLocker lock(&p->outletMutex);
        p->outlet = nullptr;
    }
    for (QObject* o : std::initializer_list<QObject*>{p->reader, p->writer, p->deviceReader, p->audioReader})
        if (o)
            disconnect(o, nullptr, this, nullptr);
    for (QThread* t : p->threads()) {
        disconnect(t, nullptr, this, nullptr);
        t->setParent(nullptr);
    }
    (void)m_pipeline.release();
}

void ScrcpySession::afterTeardown()
{
    m_deployer->stop();   // 5. the sockets are closed: the server exits within the grace period
    if (!m_userStopped && m_reconnectAfterTeardown) {
        m_reconnectAfterTeardown = false;
        m_reconnectTimer.start();
        return;
    }
    m_reconnectAfterTeardown = false;
    endRecording();
    setState(State::Stopped);
}

void ScrcpySession::onCodecMeta(quint64 generation, QSize size)
{
    onFrameSize(generation, size);
}

void ScrcpySession::onFrameSize(quint64 generation, QSize size)
{
    if (generation != m_generation || !size.isValid() || size == m_videoSize)
        return;
    m_videoSize = size;
    emit videoSizeChanged(size);
}

void ScrcpySession::onFrameWake(quint64 generation)
{
    if (generation != m_generation || m_tearingDown)
        return;
    if (m_state == State::Connecting) {
        setState(State::Streaming);
        if (m_state != State::Streaming)
            return;   // a stateChanged() receiver called stop()
        m_stableTimer.start();
    }
    emit frameReady();
    presentLatest();
}

void ScrcpySession::onStats(quint64 generation, const Stats& stats)
{
    if (generation != m_generation || m_tearingDown)
        return;
    m_stats = stats;
    emit statsChanged(stats);
}

void ScrcpySession::onDecoderFailed(quint64 generation, const QString& reason)
{
    if (generation != m_generation || m_tearingDown || m_userStopped)
        return;
    endTerminally(QStringLiteral("decoder: %1").arg(reason));
}

// ── recording ────────────────────────────────────────────────────────────────

void ScrcpySession::startRecording(const QString& path, Recorder::Container c)
{
    if (m_state == State::Stopping || m_state == State::Stopped) {
        const QString reason =
            QStringLiteral("cannot record to %1: the session is not running").arg(QDir::toNativeSeparators(path));
        emit log(QStringLiteral("recording failed: %1").arg(reason));
        emit recordingFailed(reason);
        return;
    }
    if (m_recording)
        stopRecording();
    m_recording = true;
    m_recordBase = path;
    m_recordPath = path;
    m_recordContainer = c;
    m_recordFiles = 0;
    if (m_pipeline && !m_tearingDown)
        queueRecordFile(*m_pipeline, m_videoSize);
    // else the next connection (onConnected) opens it
}

void ScrcpySession::stopRecording()
{
    if (!m_recording)
        return;
    m_recording = false;
    const QString path = m_recordPath;
    if (m_pipeline) {
        Pipeline& p = *m_pipeline;
        std::unique_ptr<Recorder> rec;
        bool neverOpened = false;   // no packet came since the start (an idle view-only stream)
        {
            QMutexLocker lock(&p.recordMutex);
            neverOpened = p.recordStart.has_value();
            p.recordStart.reset();
            rec = std::move(p.recorder);
        }
        if (neverOpened) {
            onRecordClosed(path, true, {}, 0, 0, true, {});   // "nothing was recorded"
        } else if (rec) {   // closed here, not on R: an idle stream would keep it open until its next packet
            QString error;
            const bool ok = rec->close(&error);
            onRecordClosed(rec->path(), ok, error, rec->packetsWritten(), rec->bytesWritten(), true, audioText(*rec));
        }
    }
    emit recordingChanged(false, path);
}

void ScrcpySession::queueRecordFile(Pipeline& p, QSize size)
{
    const QString path = Recorder::pathForAttempt(m_recordBase, m_recordFiles++);
    m_recordPath = path;
    bool midStream = false;
    {
        QMutexLocker lock(&p.recordMutex);
        p.recordStart = Pipeline::RecordStart{path, m_recordContainer, size};
        midStream = p.sawMedia;
    }
    // Mid-stream the file needs a config + key frame: ask for one now (the server restarts its
    // encoder), which also wakes an idle stream so that R opens the file at once.
    if (!midStream)
        return;
    if (p.writer) {
        requestKeyFrame();
    } else {   // view-only: no control socket to ask on
        emit log(QStringLiteral("recording: a view-only session cannot request a key frame; %1 starts at the "
                                "device's next one (change what is on screen if nothing gets recorded)")
                     .arg(QDir::toNativeSeparators(path)));
    }
}

void ScrcpySession::recordOnReader(ScrcpySession* self, Pipeline* p, const proto::Packet& raw)
{
    QMutexLocker lock(&p->recordMutex);
    if (raw.header.config)
        p->lastConfig = raw;
    else
        p->sawMedia = true;
    if (p->recordStart) {
        const Pipeline::RecordStart start = *std::exchange(p->recordStart, std::nullopt);
        auto rec = std::make_unique<Recorder>();
        QString error;
        const QSize size = start.size.isValid() ? start.size : p->metaSize;
        if (!rec->open(start.path, p->codecId, size, start.container, &error, p->audioExpected)
            || (p->audioKnown && !rec->setAudio(p->audioCodec, p->audioExtradata, &error))) {
            p->post([self, path = start.path, error] { self->onRecordFailed(path, error); });
        } else {
            if (!raw.header.config && !p->lastConfig.data.isEmpty())
                rec->write(p->lastConfig, nullptr);   // a config packet is only stored: cannot fail
            p->recorder = std::move(rec);
            p->post([self, path = start.path] { self->onRecordOpened(path); });
        }
    }
    if (!p->recorder)
        return;
    QString error;
    if (!p->recorder->write(raw, &error)) {   // the recorder closed itself
        const QString path = p->recorder->path();
        p->recorder.reset();
        p->post([self, path, error] { self->onRecordFailed(path, error); });
    }
}

// A thread: the audio stream's parameters are known (codec 0: there will be no audio).
void ScrcpySession::audioInfoOnReader(ScrcpySession* self, Pipeline* p, quint32 codecId, const QByteArray& extradata)
{
    QMutexLocker lock(&p->recordMutex);
    if (p->audioKnown)
        return;
    p->audioKnown = true;
    p->audioCodec = codecId;
    p->audioExtradata = extradata;
    QString error;
    if (p->recorder && !p->recorder->setAudio(codecId, extradata, &error)) {
        const QString path = p->recorder->path();
        p->recorder.reset();
        p->post([self, path, error] { self->onRecordFailed(path, error); });
    }
}

// A thread: one sound packet for the file being recorded.
void ScrcpySession::recordAudioOnReader(ScrcpySession* self, Pipeline* p, const proto::Packet& raw)
{
    QMutexLocker lock(&p->recordMutex);
    QString error;
    if (p->recorder && !p->recorder->writeAudio(raw, &error)) {   // the recorder closed itself
        const QString path = p->recorder->path();
        p->recorder.reset();
        p->post([self, path, error] { self->onRecordFailed(path, error); });
    }
}

void ScrcpySession::closeRecorderOnReader(ScrcpySession* self, Pipeline* p)
{
    std::unique_ptr<Recorder> rec;
    {
        QMutexLocker lock(&p->recordMutex);
        p->recordStart.reset();
        rec = std::move(p->recorder);
    }
    if (!rec)
        return;
    QString error;
    const bool ok = rec->close(&error);
    p->post([self, path = rec->path(), ok, error, packets = rec->packetsWritten(), bytes = rec->bytesWritten(),
             audio = audioText(*rec)] { self->onRecordClosed(path, ok, error, packets, bytes, false, audio); });
}

void ScrcpySession::onRecordOpened(const QString& path)
{
    if (!m_recording || path != m_recordPath)
        return;   // stopped (or restarted) meanwhile: stopRecording() closed that file
    emit log(QStringLiteral("recording → %1").arg(QDir::toNativeSeparators(path)));
    emit recordingChanged(true, path);
}

void ScrcpySession::onRecordFailed(const QString& path, const QString& reason)
{
    emit log(QStringLiteral("recording failed: %1").arg(reason));
    const bool current = m_recording && path == m_recordPath;
    if (current)
        m_recording = false;
    emit recordingFailed(reason);
    if (current)
        emit recordingChanged(false, path);
}

void ScrcpySession::onRecordClosed(const QString& path, bool ok, const QString& error, int packets, qint64 bytes,
                                   bool user, const QString& audio)
{
    const QString native = QDir::toNativeSeparators(path);
    if (!ok) {
        emit log(QStringLiteral("recording failed: %1").arg(error));
        emit recordingFailed(error);
        return;
    }
    if (packets == 0) {
        // Told to the user either way: after a stop of theirs, or when the stream ended first.
        const QString text = QStringLiteral("nothing was recorded to %1 (%2)")
                                 .arg(native, user ? QStringLiteral("no key frame arrived")
                                                   : QStringLiteral("the stream ended before a key frame arrived"));
        emit log(QStringLiteral("recording: %1").arg(text));
        emit recordingFailed(text);
        return;
    }
    emit log(QStringLiteral("recording saved → %1 (%2 packets, %3%4)").arg(native).arg(packets).arg(sizeText(bytes), audio));
}

void ScrcpySession::endRecording()
{
    if (!m_recording)
        return;
    m_recording = false;   // the pipeline is gone: R closed the file before it ended
    emit recordingChanged(false, m_recordPath);
}

} // namespace sp
