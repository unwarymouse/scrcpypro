#include "sp/protocol/Constants.h"
#include "sp/protocol/FrameHeader.h"
#include "sp/video/Recorder.h"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/frame.h>
#include <libavutil/log.h>
}

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QTemporaryDir>
#include <QtTest>

using namespace sp;
using Container = Recorder::Container;

namespace {

const QSize kPortrait(216, 480), kLandscape(480, 216);

// A captured stream file: 64-byte device name, 12-byte codec meta, then 12-byte-header packets.
struct Capture {
    proto::CodecMeta meta;
    QList<proto::Packet> packets;
};

bool loadCapture(const char* fileName, Capture* out, QString* error)
{
    QFile file(QStringLiteral(TESTS_DIR "/fixtures/") + QLatin1String(fileName));
    if (!file.open(QIODevice::ReadOnly)) {
        *error = file.errorString();
        return false;
    }
    const QByteArray all = file.readAll();
    const auto* p = reinterpret_cast<const uchar*>(all.constData());
    qsizetype pos = proto::kDeviceNameLen;
    out->meta = proto::CodecMeta::parse(p + pos);
    pos += proto::kCodecMetaLen;
    while (pos + proto::kFrameHeaderLen <= all.size()) {
        proto::Packet packet;
        packet.header = proto::FrameHeader::parse(p + pos);
        pos += proto::kFrameHeaderLen;
        packet.data = all.mid(pos, packet.header.size);
        pos += packet.header.size;
        out->packets.append(packet);
    }
    if (pos != all.size()) {
        *error = QStringLiteral("truncated fixture");
        return false;
    }
    return true;
}

// What libavformat (and libavcodec) make of a recorded file.
struct Probe {
    QString error;
    int streams = 0;
    AVCodecID codec = AV_CODEC_ID_NONE;
    QSize size;              // stream parameters after avformat_find_stream_info
    double durationS = 0;    // container duration
    int packets = 0;         // av_read_frame of the video stream
    int keyPackets = 0;
    QList<QSize> frameSizes; // every decoded frame
};

Probe probe(const QString& path)
{
    Probe out;
    AVFormatContext* ctx = nullptr;
    int r = avformat_open_input(&ctx, path.toUtf8().constData(), nullptr, nullptr);
    if (r < 0) {
        out.error = QStringLiteral("avformat_open_input failed (%1)").arg(r);
        return out;
    }
    if ((r = avformat_find_stream_info(ctx, nullptr)) < 0) {
        out.error = QStringLiteral("avformat_find_stream_info failed (%1)").arg(r);
        avformat_close_input(&ctx);
        return out;
    }
    out.streams = int(ctx->nb_streams);
    const AVCodecParameters* par = ctx->streams[0]->codecpar;
    out.codec = par->codec_id;
    out.size = QSize(par->width, par->height);
    out.durationS = ctx->duration == AV_NOPTS_VALUE ? 0 : double(ctx->duration) / AV_TIME_BASE;

    const AVCodec* codec = avcodec_find_decoder(par->codec_id);
    AVCodecContext* dec = codec ? avcodec_alloc_context3(codec) : nullptr;
    if (!dec || avcodec_parameters_to_context(dec, par) < 0 || avcodec_open2(dec, codec, nullptr) < 0) {
        out.error = QStringLiteral("decoder setup failed");
        avcodec_free_context(&dec);
        avformat_close_input(&ctx);
        return out;
    }
    AVPacket* pkt = av_packet_alloc();
    AVFrame* frame = av_frame_alloc();
    const auto drain = [&] {
        while (avcodec_receive_frame(dec, frame) == 0)
            out.frameSizes << QSize(frame->width, frame->height);
    };
    while (av_read_frame(ctx, pkt) >= 0) {
        if (pkt->stream_index == 0) {
            ++out.packets;
            if (pkt->flags & AV_PKT_FLAG_KEY)
                ++out.keyPackets;
            if (avcodec_send_packet(dec, pkt) == 0)
                drain();
        }
        av_packet_unref(pkt);
    }
    avcodec_send_packet(dec, nullptr);
    drain();
    av_frame_free(&frame);
    av_packet_free(&pkt);
    avcodec_free_context(&dec);
    avformat_close_input(&ctx);
    return out;
}

// Opens `path`, feeds packets [from, end) and closes; false (with text) on any recorder error.
bool record(const Capture& capture, const QString& path, Container c, int from, Recorder* rec, QString* error)
{
    if (!rec->open(path, capture.meta.codecId, QSize(int(capture.meta.width), int(capture.meta.height)), c, error))
        return false;
    for (qsizetype i = from; i < capture.packets.size(); ++i)
        if (!rec->write(capture.packets.at(i), error))
            return false;
    return rec->close(error);
}

} // namespace

class RecorderTest : public QObject {
    Q_OBJECT

    QTemporaryDir m_dir;
    Capture m_h264;

private slots:
    void initTestCase()
    {
        av_log_set_level(AV_LOG_ERROR);   // pristine output: no muxer / decoder chatter
        QVERIFY(m_dir.isValid());
        QString error;
        QVERIFY2(loadCapture("scrcpy-3.3.4-h264-480p.bin", &m_h264, &error), qPrintable(error));
        QCOMPARE(m_h264.packets.size(), 85);
    }

    void records_whole_fixture_data()
    {
        QTest::addColumn<int>("container");
        QTest::addColumn<QString>("name");
        QTest::newRow("mkv") << int(Container::Mkv) << QStringLiteral("whole.mkv");
        QTest::newRow("mp4") << int(Container::Mp4) << QStringLiteral("whole.mp4");
    }

    void records_whole_fixture()
    {
        QFETCH(int, container);
        QFETCH(QString, name);
        const QString path = m_dir.filePath(name);
        Recorder rec;
        QString error;
        QVERIFY2(record(m_h264, path, Container(container), 0, &rec, &error), qPrintable(error));
        QVERIFY(!rec.isOpen());
        QCOMPARE(rec.packetsWritten(), 82);   // 85 minus the 3 config packets
        QCOMPARE(rec.droppedPackets(), 0);
        QCOMPARE(rec.bytesWritten(), QFileInfo(path).size());
        QVERIFY(rec.bytesWritten() > 100000 * 9 / 10);   // ~ the 100946-byte capture

        const Probe p = probe(path);
        QVERIFY2(p.error.isEmpty(), qPrintable(p.error));
        QCOMPARE(p.streams, 1);
        QCOMPARE(p.codec, AV_CODEC_ID_H264);
        QCOMPARE(p.size, kPortrait);   // the first SPS
        QVERIFY2(p.durationS >= 8.0, qPrintable(QString::number(p.durationS)));
        QCOMPARE(p.packets, 82);
        QCOMPARE(p.keyPackets, 3);
        // The rotation (config 13: landscape, config 67: portrait again) travels in-band (the new
        // SPS is prepended to the next key frame): the recording decodes to both sizes, in order,
        // in mkv and in mp4 alike. Both containers keep the first size in their stream header
        // (mp4: tkhd + avcC = 216x480); whether a player rescales the landscape part to that size
        // or follows the in-band SPS is up to the player (FFmpeg follows it).
        QVERIFY2(p.frameSizes.size() >= 80, qPrintable(QString::number(p.frameSizes.size())));
        QCOMPARE(p.frameSizes.first(), kPortrait);
        QVERIFY(p.frameSizes.contains(kLandscape));
        QCOMPARE(p.frameSizes.last(), kPortrait);
    }

    // A recording that starts mid-stream begins at the next config packet + key frame.
    void starts_at_next_config_and_key_frame()
    {
        const QString path = m_dir.filePath(QStringLiteral("mid.mkv"));
        Recorder rec;
        QString error;
        QVERIFY2(record(m_h264, path, Container::Mkv, 20, &rec, &error), qPrintable(error));
        QCOMPARE(rec.droppedPackets(), 67 - 20);   // P frames 20..66: no SPS yet
        QCOMPARE(rec.packetsWritten(), 85 - 68);   // key frame 68 .. 84
        const Probe p = probe(path);
        QVERIFY2(p.error.isEmpty(), qPrintable(p.error));
        QCOMPARE(p.packets, 17);
        QCOMPARE(p.keyPackets, 1);
        QCOMPARE(p.size, kPortrait);
        QCOMPARE(p.frameSizes.size(), 17);
        // Rebased to the first written packet: span 68..84 plus the last packet's 100 ms.
        const double expected = double(m_h264.packets.at(84).header.ptsUs - m_h264.packets.at(68).header.ptsUs
                                       + Recorder::kLastPacketDurationUs) / 1e6;
        QVERIFY2(qAbs(p.durationS - expected) < 0.01, qPrintable(QStringLiteral("%1 vs %2").arg(p.durationS).arg(expected)));

        // From packet 2: config 13 is the extradata, 14 the first key frame.
        const QString landscape = m_dir.filePath(QStringLiteral("mid-landscape.mkv"));
        Recorder rec2;
        QVERIFY2(record(m_h264, landscape, Container::Mkv, 2, &rec2, &error), qPrintable(error));
        QCOMPARE(rec2.droppedPackets(), 11);   // 2..12
        QCOMPARE(rec2.packetsWritten(), 70);   // 14..84 without config 67
        const Probe p2 = probe(landscape);
        QVERIFY2(p2.error.isEmpty(), qPrintable(p2.error));
        QCOMPARE(p2.size, kLandscape);
        QCOMPARE(p2.frameSizes.first(), kLandscape);
        QCOMPARE(p2.frameSizes.last(), kPortrait);
    }

    // No key frame ever arrived: nothing to play, so no empty file is left behind.
    void nothing_recorded_leaves_no_file()
    {
        const QString path = m_dir.filePath(QStringLiteral("nothing.mkv"));
        Recorder rec;
        QString error;
        QVERIFY2(rec.open(path, proto::kCodecH264, kPortrait, Container::Mkv, &error), qPrintable(error));
        QVERIFY(rec.isOpen());
        QVERIFY(QFile::exists(path));
        for (int i = 2; i < 10; ++i)
            QVERIFY(rec.write(m_h264.packets.at(i), &error));
        QVERIFY2(rec.close(&error), qPrintable(error));
        QCOMPARE(rec.packetsWritten(), 0);
        QCOMPARE(rec.droppedPackets(), 8);
        QVERIFY(!QFile::exists(path));
    }

    // A config the muxer cannot turn into a header (no SPS/PPS): the stub file is removed.
    void header_failure_removes_file()
    {
        const QString path = m_dir.filePath(QStringLiteral("badheader.mkv"));
        Recorder rec;
        QString error;
        QVERIFY2(rec.open(path, proto::kCodecH264, kPortrait, Container::Mkv, &error), qPrintable(error));
        proto::Packet config;
        config.header.config = true;
        config.data = QByteArray::fromHex("0000000109f0");   // an access unit delimiter only
        config.header.size = quint32(config.data.size());
        QVERIFY(rec.write(config, &error));
        QVERIFY(!rec.write(m_h264.packets.at(1), &error));   // the key frame: header time
        QVERIFY2(error.contains(QStringLiteral("header")), qPrintable(error));
        QVERIFY(!rec.isOpen());
        QVERIFY(!QFile::exists(path));
        QVERIFY(rec.close(&error));
    }

    void open_unwritable_path_fails_with_text()
    {
        Recorder rec;
        QString error;
        const QString path = m_dir.filePath(QStringLiteral("no/such/dir/x.mkv"));
        QVERIFY(!rec.open(path, proto::kCodecH264, kPortrait, Container::Mkv, &error));
        QVERIFY(!error.isEmpty());
        QVERIFY2(error.contains(QDir::toNativeSeparators(path)) || error.contains(path), qPrintable(error));
        QVERIFY(!rec.isOpen());
        QVERIFY(!rec.write(m_h264.packets.at(0), &error));   // not open
        QVERIFY(rec.close(&error));

        error.clear();
        QVERIFY(!rec.open(m_dir.filePath(QStringLiteral("x.mkv")), proto::kCodecAV1, kPortrait, Container::Mkv, &error));
        QVERIFY2(error.contains(QStringLiteral("av1")), qPrintable(error));
    }

    void close_twice_is_safe()
    {
        const QString path = m_dir.filePath(QStringLiteral("twice.mp4"));
        Recorder rec;
        QString error;
        QVERIFY(rec.close(&error));   // never opened
        QVERIFY2(record(m_h264, path, Container::Mp4, 0, &rec, &error), qPrintable(error));
        const qint64 size = QFileInfo(path).size();
        QVERIFY(rec.close(&error));
        QVERIFY(rec.close(nullptr));
        QCOMPARE(QFileInfo(path).size(), size);
        QCOMPARE(rec.packetsWritten(), 82);
        QCOMPARE(rec.path(), path);

        // Reopening starts a fresh file with fresh counters.
        const QString again = m_dir.filePath(QStringLiteral("again.mkv"));
        QVERIFY2(record(m_h264, again, Container::Mkv, 60, &rec, &error), qPrintable(error));
        QCOMPARE(rec.packetsWritten(), 17);
        QCOMPARE(rec.droppedPackets(), 7);
    }

    void path_helpers()
    {
        QCOMPARE(Recorder::pathForAttempt(QStringLiteral("a/b.mkv"), 2), QStringLiteral("a/b-reconnect2.mkv"));
        QCOMPARE(Recorder::pathForAttempt(QStringLiteral("a/b.mkv"), 0), QStringLiteral("a/b.mkv"));
        QCOMPARE(Recorder::pathForAttempt(QStringLiteral("C:/x/rec.mp4"), 1), QStringLiteral("C:/x/rec-reconnect1.mp4"));
        QCOMPARE(Recorder::pathForAttempt(QStringLiteral("a/b"), 3), QStringLiteral("a/b-reconnect3"));
        QCOMPARE(Recorder::pathForAttempt(QString(), 3), QString());

        // A reconnect file never replaces an existing one.
        const QString base = m_dir.filePath(QStringLiteral("taken.mkv"));
        const QString first = m_dir.filePath(QStringLiteral("taken-reconnect1.mkv"));
        QCOMPARE(Recorder::pathForAttempt(base, 1), first);
        for (const QString& name : {first, m_dir.filePath(QStringLiteral("taken-reconnect1-2.mkv"))}) {
            QFile f(name);
            QVERIFY(f.open(QIODevice::WriteOnly));
        }
        QCOMPARE(Recorder::pathForAttempt(base, 1), m_dir.filePath(QStringLiteral("taken-reconnect1-3.mkv")));
        QCOMPARE(Recorder::pathForAttempt(base, 2), m_dir.filePath(QStringLiteral("taken-reconnect2.mkv")));

        const QString mkv = Recorder::suggestedName(QStringLiteral("C:/rec"), QStringLiteral("192.168.1.190:5555"), Container::Mkv);
        QVERIFY2(QRegularExpression(QStringLiteral("^C:/rec/scrcpy-192\\.168\\.1\\.190-5555-\\d{4}-\\d\\d-\\d\\d_\\d\\d-\\d\\d-\\d\\d\\.mkv$"))
                     .match(mkv)
                     .hasMatch(),
                 qPrintable(mkv));
        const QString mp4 = Recorder::suggestedName(QStringLiteral("C:/rec"), QStringLiteral("2B141FDH2004G3"), Container::Mp4);
        QVERIFY2(mp4.startsWith(QStringLiteral("C:/rec/scrcpy-2B141FDH2004G3-")) && mp4.endsWith(QStringLiteral(".mp4")),
                 qPrintable(mp4));

        QCOMPARE(Recorder::containerForPath(QStringLiteral("a/b.MP4")), Container::Mp4);
        QCOMPARE(Recorder::containerForPath(QStringLiteral("a/b.mkv")), Container::Mkv);
        QCOMPARE(Recorder::containerForPath(QStringLiteral("a/b")), Container::Mkv);
    }
};

QTEST_GUILESS_MAIN(RecorderTest)
#include "recorder_test.moc"
