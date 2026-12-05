#include "sp/net/Socket.h"
#include "sp/protocol/Constants.h"
#include "sp/protocol/ControlMessage.h"
#include "sp/protocol/DeviceMessage.h"
#include "sp/protocol/FrameHeader.h"
#include "sp/session/DeviceMessageReader.h"
#include "sp/video/VideoStreamReader.h"

#include <QDeadlineTimer>
#include <QFile>
#include <QProcess>
#include <QScopeGuard>
#include <QTcpServer>
#include <QTemporaryDir>
#include <QThread>
#include <QtEndian>
#include <QtTest>

#include <algorithm>
#include <memory>
#include <optional>
#include <thread>

using namespace sp;

namespace {

const QString kFixture = QStringLiteral(TESTS_DIR "/fixtures/scrcpy-3.3.4-h264-480p.bin");
constexpr int kFixturePackets = 85, kFixtureConfigs = 3;

// tests/fake_scrcpy_server.py as a child process; killed on destruction.
class FakeServer
{
public:
    ~FakeServer()
    {
        if (m_process.state() != QProcess::NotRunning) {
            m_process.kill();
            m_process.waitForFinished(3000);
        }
    }

    // Starts the server on port 0 (the OS picks a free one) and reads the bound port from its
    // "listening on <port>" line.
    bool start(const QString& fixture, const QStringList& flags)
    {
        m_process.setWorkingDirectory(QStringLiteral(TESTS_DIR));
        m_process.start(QStringLiteral(TESTS_PYTHON),
                        QStringList{QStringLiteral(TESTS_DIR "/fake_scrcpy_server.py"), QStringLiteral("0"), fixture} + flags);
        if (!m_process.waitForStarted(5000))
            return false;
        const QByteArray marker = "fake_scrcpy_server: listening on ";
        QByteArray out;
        QDeadlineTimer deadline(5000);
        while (!out.contains(marker) || !out.mid(out.indexOf(marker)).contains('\n')) {
            if (deadline.hasExpired() || !m_process.waitForReadyRead(int(deadline.remainingTime())))
                return false;
            out += m_process.readAllStandardOutput();
        }
        const qsizetype at = out.indexOf(marker) + marker.size();
        port = quint16(out.mid(at, out.indexOf('\n', at) - at).trimmed().toUInt());
        return port != 0;
    }

    // Connects the video socket like ServerDeployer: dummy byte (forward mode), then, unless
    // name is null (a control socket must be connected first), the 64-byte device name.
    bool connect(net::Socket* socket, bool forward, QByteArray* name)
    {
        if (!socket->connect(QStringLiteral("127.0.0.1"), port, 2000))
            return false;
        char dummy = 1;
        if (forward && (!socket->recvAll(&dummy, 1, 2000) || dummy != 0))
            return false;
        return !name || readName(socket, name);
    }

    static bool readName(net::Socket* socket, QByteArray* name)
    {
        name->resize(proto::kDeviceNameLen);
        return socket->recvAll(name->data(), proto::kDeviceNameLen, 2000);
    }

    // True once the server has exited by itself with code 0 (waitForFinished() is false when it already has).
    bool exitsCleanly(int ms)
    {
        if (m_process.state() != QProcess::NotRunning && !m_process.waitForFinished(ms))
            return false;
        return m_process.exitStatus() == QProcess::NormalExit && m_process.exitCode() == 0;
    }

    quint16 port = 0;

private:
    QProcess m_process;
};

// A VideoStreamReader on its own QThread; signals land (queued) on the test thread.
struct Harness
{
    QThread thread;
    VideoStreamReader* reader = nullptr;
    QObject context;  // receiver living on the test thread

    bool gotMeta = false;
    proto::CodecMeta meta;
    QList<proto::Packet> merged, raw;
    bool done = false, error = false;
    QString reason;

    explicit Harness(net::Socket socket)
    {
        reader = new VideoStreamReader(std::move(socket));
        reader->moveToThread(&thread);
        QObject::connect(&thread, &QThread::started, reader, &VideoStreamReader::run);
        QObject::connect(reader, &VideoStreamReader::finished, &thread, &QThread::quit);
        QObject::connect(reader, &VideoStreamReader::codecMeta, &context, [this](proto::CodecMeta m) {
            gotMeta = true;
            meta = m;
        });
        QObject::connect(reader, &VideoStreamReader::packet, &context, [this](const proto::Packet& p) { merged.append(p); });
        QObject::connect(reader, &VideoStreamReader::rawPacket, &context, [this](const proto::Packet& p) { raw.append(p); });
        QObject::connect(reader, &VideoStreamReader::finished, &context, [this](bool e, const QString& r) {
            done = true;
            error = e;
            reason = r;
        });
        thread.start();
    }

    ~Harness()
    {
        reader->stop();
        thread.quit();
        thread.wait(5000);
        delete reader;
    }

    int rawConfigs() const
    {
        return int(std::count_if(raw.cbegin(), raw.cend(), [](const proto::Packet& p) { return p.header.config; }));
    }

    // Bytes the reader must have consumed: codec meta + every header + payload.
    quint64 expectedBytes() const
    {
        quint64 n = gotMeta ? proto::kCodecMetaLen : 0;
        for (const auto& p : raw)
            n += proto::kFrameHeaderLen + quint64(p.data.size());
        return n;
    }
};

// A stream file with the fixture's device name, the given codec meta and trailing bytes.
QString writeStream(const QTemporaryDir& dir, const QString& name, quint32 codecId, const QByteArray& tail)
{
    QFile fixture(kFixture);
    if (!fixture.open(QIODevice::ReadOnly))
        return {};
    QByteArray data = fixture.read(proto::kDeviceNameLen);
    QByteArray meta(proto::kCodecMetaLen, Qt::Uninitialized);
    auto* p = reinterpret_cast<uchar*>(meta.data());
    qToBigEndian(codecId, p);
    qToBigEndian(quint32(216), p + 4);
    qToBigEndian(quint32(480), p + 8);
    data += meta + tail;
    const QString path = dir.filePath(name);
    QFile out(path);
    if (!out.open(QIODevice::WriteOnly) || out.write(data) != data.size())
        return {};
    return path;
}

} // namespace

class StreamReaderTest : public QObject
{
    Q_OBJECT

private slots:
    void streams_fixture_then_stop();
    void streams_whole_fixture_unpaced();
    void fake_server_exit_after();
    void codec_meta_errors_data();
    void codec_meta_errors();
    void invalid_packet_size_data();
    void invalid_packet_size();
    void fake_server_control_channel();
    void device_reader_largest_clipboard_then_more();
};

void StreamReaderTest::streams_fixture_then_stop()
{
    FakeServer server;
    QVERIFY(server.start(kFixture, {QStringLiteral("--forward"), QStringLiteral("--rate"), QStringLiteral("30")}));
    net::Socket socket;
    QByteArray name;
    QVERIFY(server.connect(&socket, true, &name));
    QCOMPARE(QString::fromUtf8(name.constData()), QStringLiteral("Pixel 8 Pro"));

    Harness h(std::move(socket));
    QTRY_VERIFY_WITH_TIMEOUT(h.merged.size() >= 30, 10000);
    QVERIFY(h.gotMeta);
    QCOMPARE(h.meta.codecId, proto::kCodecH264);
    QCOMPARE(h.meta.width, 216u);
    QCOMPARE(h.meta.height, 480u);
    QVERIFY(h.merged.first().data.startsWith(QByteArray::fromHex("0000000167")));
    QVERIFY(h.merged.first().header.keyFrame);
    QCOMPARE(h.merged.first().header.size, quint32(h.merged.first().data.size()));
    QVERIFY(h.raw.first().header.config);
    QVERIFY(!h.done);

    h.reader->stop();  // direct call from the test thread: thread-safe
    QTRY_VERIFY_WITH_TIMEOUT(h.done, 2000);
    QVERIFY(h.thread.wait(2000));
    QCOMPARE(h.error, false);
    QCOMPARE(h.reason, QStringLiteral("stopped"));
    QVERIFY(h.raw.size() < kFixturePackets);  // paced at 30/s: stopped well before the end
    QCOMPARE(h.raw.size(), h.merged.size() + h.rawConfigs());
    // stop() may land between a packet's header and payload: that header counts, its packet is never emitted.
    QVERIFY(h.reader->bytesReceived() >= h.expectedBytes());
    QVERIFY(h.reader->bytesReceived() <= h.expectedBytes() + proto::kFrameHeaderLen);
}

void StreamReaderTest::streams_whole_fixture_unpaced()
{
    FakeServer server;
    QVERIFY(server.start(kFixture, {QStringLiteral("--rate"), QStringLiteral("0")}));
    net::Socket socket;
    QByteArray name;
    QVERIFY(server.connect(&socket, false, &name));

    Harness h(std::move(socket));
    QTRY_COMPARE_WITH_TIMEOUT(h.raw.size(), kFixturePackets, 10000);
    QTRY_COMPARE_WITH_TIMEOUT(h.merged.size(), kFixturePackets - kFixtureConfigs, 2000);
    QCOMPARE(h.rawConfigs(), kFixtureConfigs);
    // Every config (raw 0/13/67) is merged into the key frame that follows it (merged 0/12/65).
    for (int i : {0, 12, 65}) {
        QVERIFY2(h.merged.at(i).data.startsWith(QByteArray::fromHex("0000000167")), qPrintable(QString::number(i)));
        QVERIFY(h.merged.at(i).header.keyFrame);
    }
    QCOMPARE(h.merged.at(1).data, h.raw.at(2).data);  // a non-key packet passes through untouched
    QCOMPARE(h.reader->bytesReceived(), h.expectedBytes());

    // The server now idles like a device on a static screen; stop() ends the read cleanly.
    QTest::qWait(100);
    QVERIFY(!h.done);
    h.reader->stop();
    QTRY_VERIFY_WITH_TIMEOUT(h.done, 2000);
    QCOMPARE(h.error, false);
    QCOMPARE(h.reason, QStringLiteral("stopped"));
    QVERIFY(h.thread.wait(2000));
    QVERIFY(server.exitsCleanly(5000));  // the server exits once the video peer is gone
}

void StreamReaderTest::fake_server_exit_after()
{
    FakeServer server;
    QVERIFY(server.start(kFixture, {QStringLiteral("--forward"), QStringLiteral("--rate"), QStringLiteral("0"),
                                    QStringLiteral("--exit-after"), QStringLiteral("20")}));
    net::Socket socket;
    QByteArray name;
    QVERIFY(server.connect(&socket, true, &name));

    Harness h(std::move(socket));
    QTRY_VERIFY_WITH_TIMEOUT(h.done, 5000);
    QCOMPARE(h.error, true);
    QCOMPARE(h.reason, QStringLiteral("connection closed"));
    QCOMPARE(h.raw.size(), 20);
    QCOMPARE(h.merged.size(), 20 - 2);  // raw 0..19 holds configs 0 and 13
    QVERIFY(h.thread.wait(2000));
    QVERIFY(server.exitsCleanly(5000));
}

void StreamReaderTest::codec_meta_errors_data()
{
    QTest::addColumn<quint32>("codecId");
    QTest::addColumn<QString>("reason");
    QTest::newRow("disabled") << proto::kCodecDisabled << QStringLiteral("video disabled by device");
    QTest::newRow("config error") << proto::kCodecError << QStringLiteral("device configuration error");
    QTest::newRow("audio codec") << proto::kCodecOpus << QStringLiteral("unsupported codec opus");
    QTest::newRow("unknown") << quint32(0x12345678) << QStringLiteral("unsupported codec unknown(0x12345678)");
}

void StreamReaderTest::codec_meta_errors()
{
    QFETCH(quint32, codecId);
    QFETCH(QString, reason);
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = writeStream(dir, QStringLiteral("codec.bin"), codecId, {});
    QVERIFY(!path.isEmpty());

    FakeServer server;
    QVERIFY(server.start(path, {QStringLiteral("--forward")}));
    net::Socket socket;
    QByteArray name;
    QVERIFY(server.connect(&socket, true, &name));

    Harness h(std::move(socket));
    QTRY_VERIFY_WITH_TIMEOUT(h.done, 5000);
    QCOMPARE(h.error, true);
    QCOMPARE(h.reason, reason);
    QVERIFY(!h.gotMeta);
    QVERIFY(h.raw.isEmpty());
    QVERIFY(h.thread.wait(2000));
}

void StreamReaderTest::invalid_packet_size_data()
{
    QTest::addColumn<quint32>("size");
    QTest::newRow("zero") << quint32(0);
    QTest::newRow("over 16 MiB") << quint32((16u << 20) + 1);
}

void StreamReaderTest::invalid_packet_size()
{
    QFETCH(quint32, size);
    proto::FrameHeader header;
    header.ptsUs = 1000;
    header.size = size;
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString path = writeStream(dir, QStringLiteral("size.bin"), proto::kCodecH264, header.serialize());
    QVERIFY(!path.isEmpty());

    FakeServer server;
    QVERIFY(server.start(path, {QStringLiteral("--rate"), QStringLiteral("0")}));
    net::Socket socket;
    QByteArray name;
    QVERIFY(server.connect(&socket, false, &name));

    Harness h(std::move(socket));
    QTRY_VERIFY_WITH_TIMEOUT(h.done, 5000);
    QCOMPARE(h.error, true);
    QCOMPARE(h.reason, QStringLiteral("invalid packet size %1").arg(size));
    QVERIFY(h.gotMeta);
    QVERIFY(h.raw.isEmpty());
    QVERIFY(h.thread.wait(2000));
}

void StreamReaderTest::fake_server_control_channel()
{
    QTemporaryDir dir;
    QVERIFY(dir.isValid());
    const QString dump = dir.filePath(QStringLiteral("control.bin"));
    const QString clipText = QString::fromUtf8("h\xc3\xa9llo");  // non-ASCII: the length is in UTF-8 bytes
    FakeServer server;
    QVERIFY(server.start(kFixture, {QStringLiteral("--forward"), QStringLiteral("--control"), QStringLiteral("--send-clipboard"),
                                    clipText, QStringLiteral("--dump-control"), dump}));
    net::Socket video;
    QVERIFY(server.connect(&video, true, nullptr));
    net::Socket control;
    QVERIFY(control.connect(QStringLiteral("127.0.0.1"), server.port, 2000));
    QByteArray name;
    QVERIFY(FakeServer::readName(&video, &name));  // streaming starts once both sockets are up
    QCOMPARE(QString::fromUtf8(name.constData()), QStringLiteral("Pixel 8 Pro"));

    const QByteArray sent = proto::setClipboard(7, false, QStringLiteral("abc")) + proto::rotateDevice()
        + proto::setClipboard(0, true, QStringLiteral("no ack")) + proto::injectKeycode(proto::KeyAction::Down, 4, 0, 0);
    QVERIFY(control.sendAll(sent.constData(), int(sent.size())));

    // One ACK_CLIPBOARD (seq 7; none for seq 0) and one CLIPBOARD (~500 ms after the connection),
    // in either order: read device messages and dispatch on the type byte.
    QList<quint64> acks;
    QList<QByteArray> clips;
    while (acks.size() + clips.size() < 2) {
        quint8 type = 0xff;
        QVERIFY(control.recvAll(&type, 1, 2000));
        if (type == quint8(proto::DeviceMsgType::AckClipboard)) {
            uchar seq[8];
            QVERIFY(control.recvAll(seq, 8, 2000));
            acks.append(qFromBigEndian<quint64>(seq));
        } else if (type == quint8(proto::DeviceMsgType::Clipboard)) {
            uchar len[4];
            QVERIFY(control.recvAll(len, 4, 2000));
            QByteArray text(qFromBigEndian<quint32>(len), Qt::Uninitialized);
            QVERIFY(control.recvAll(text.data(), int(text.size()), 2000));
            clips.append(text);
        } else {
            QFAIL(qPrintable(QStringLiteral("unexpected device message type %1").arg(type)));
        }
    }
    QCOMPARE(acks, QList<quint64>{7});
    QCOMPARE(clips, QList<QByteArray>{clipText.toUtf8()});
    char extra = 0;
    QCOMPARE(control.recvSome(&extra, 1, 300), -1);  // timeout: nothing else was sent

    QFile file(dump);
    QTRY_VERIFY_WITH_TIMEOUT(file.size() == sent.size(), 2000);
    QVERIFY(file.open(QIODevice::ReadOnly));
    QCOMPARE(file.readAll(), sent);

    video.close();  // the server exits once the video peer is gone, control still open
    QVERIFY(server.exitsCleanly(5000));
    QCOMPARE(control.recvSome(&extra, 1, 2000), 0);  // ...and closes the control socket too: EOF
}

// The largest clipboard the protocol allows (256 KiB with its header) followed at once by more
// messages: the stock client never reads past its 256 KiB buffer, so neither may the X reader.
// Reading a whole 64 KiB chunk there overflowed the parser and ended device messages for good.
void StreamReaderTest::device_reader_largest_clipboard_then_more()
{
    QTcpServer probe;
    QVERIFY(probe.listen(QHostAddress::LocalHost, 0));
    const quint16 port = probe.serverPort();
    probe.close();
    net::Socket listener;
    QVERIFY(listener.listen(QStringLiteral("127.0.0.1"), port, 1));
    net::Socket client;
    QVERIFY(client.connect(QStringLiteral("127.0.0.1"), port, 2000));
    std::optional<net::Socket> device = listener.accept(2000);
    QVERIFY(device.has_value());

    const QByteArray ack1 = QByteArray::fromHex("010000000000000001");
    const qsizetype textLen = proto::DeviceMessageParser::kMaxBuffered - 5;
    QByteArray clip(5, Qt::Uninitialized);
    clip[0] = char(proto::DeviceMsgType::Clipboard);
    qToBigEndian(quint32(textLen), reinterpret_cast<uchar*>(clip.data()) + 1);
    clip += QByteArray(textLen, 'x');
    const QByteArray ack2 = QByteArray::fromHex("010000000000000002");
    const QByteArray stream = ack1 + clip + ack2;

    QThread thread;
    auto* reader = new DeviceMessageReader(&client);
    reader->moveToThread(&thread);
    std::thread sender([&] { device->sendAll(stream.constData(), int(stream.size())); });
    // Also on a failed check: wake both blocked sides, then join them.
    const auto cleanup = qScopeGuard([&] {
        reader->stop();
        device->shutdown();
        sender.join();
        thread.quit();
        thread.wait(5000);
        delete reader;
    });
    QObject context;
    QList<quint64> acks;
    qsizetype clipLen = -1;
    bool done = false, error = false;
    QObject::connect(&thread, &QThread::started, reader, &DeviceMessageReader::run);
    QObject::connect(reader, &DeviceMessageReader::finished, &thread, &QThread::quit);
    QObject::connect(reader, &DeviceMessageReader::ackClipboard, &context, [&](quint64 seq) { acks.append(seq); });
    QObject::connect(reader, &DeviceMessageReader::clipboard, &context, [&](const QString& text) { clipLen = text.size(); });
    QObject::connect(reader, &DeviceMessageReader::finished, &context, [&](bool e) {
        done = true;
        error = e;
    });
    thread.start();

    QTRY_COMPARE_WITH_TIMEOUT(acks.size(), 2, 5000);
    QCOMPARE(acks, (QList<quint64>{1, 2}));
    QCOMPARE(clipLen, textLen);
    QVERIFY(!done);   // still reading: the stream was valid

    device->shutdown();   // the device goes away: an ordinary end
    QTRY_VERIFY_WITH_TIMEOUT(done, 5000);
    QCOMPARE(error, false);
    QVERIFY(thread.wait(2000));
}

QTEST_GUILESS_MAIN(StreamReaderTest)
#include "stream_reader_test.moc"
