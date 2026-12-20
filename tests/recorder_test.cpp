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

#include <utility>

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
    AVCodecID audioCodec = AV_CODEC_ID_NONE;   // of stream 1, if there is one
    int audioPackets = 0;
    double firstAudioS = -1, lastAudioS = -1;  // their timestamps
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
    if (ctx->nb_streams > 1)
        out.audioCodec = ctx->streams[1]->codecpar->codec_id;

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
        if (pkt->stream_index == 1) {
            ++out.audioPackets;
            out.lastAudioS = double(pkt->pts) * av_q2d(ctx->streams[1]->time_base);
            if (out.firstAudioS < 0)
                out.firstAudioS = out.lastAudioS;
        }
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

    // Video and sound in one file: the header waits for the audio parameters, the video that
    // arrived meanwhile is kept, and sound from before the first picture is left out.
    void records_audio_data()
    {
        QTest::addColumn<int>("container");
        QTest::addColumn<bool>("opus");
        QTest::addColumn<QString>("name");
        QTest::newRow("opus mkv") << int(Container::Mkv) << true << QStringLiteral("audio-opus.mkv");
        QTest::newRow("opus mp4") << int(Container::Mp4) << true << QStringLiteral("audio-opus.mp4");
        QTest::newRow("raw mkv") << int(Container::Mkv) << false << QStringLiteral("audio-raw.mkv");
    }

    void records_audio()
    {
        QFETCH(int, container);
        QFETCH(bool, opus);
        QFETCH(QString, name);
        QList<proto::Packet> audio;
        QByteArray extradata;
        const qint64 origin = m_h264.packets.at(1).header.ptsUs;   // packet 0 is the config
        if (opus) {
            QFile file(QStringLiteral(TESTS_DIR "/fixtures/scrcpy-audio-opus.bin"));
            QVERIFY(file.open(QIODevice::ReadOnly));
            const QByteArray all = file.readAll();
            const auto* p = reinterpret_cast<const uchar*>(all.constData());
            for (qsizetype pos = 4; pos + proto::kFrameHeaderLen <= all.size();) {
                proto::Packet packet;
                packet.header = proto::FrameHeader::parse(p + pos);
                packet.data = all.mid(pos + proto::kFrameHeaderLen, packet.header.size);
                pos += proto::kFrameHeaderLen + packet.header.size;
                if (packet.header.config)
                    extradata = packet.data;
                else
                    audio.append(packet);
            }
            QCOMPARE(audio.size(), 51);
        } else {
            for (int i = 0; i < 51; ++i) {
                proto::Packet packet;
                packet.data = QByteArray(960 * 4, char(i));
                packet.header.size = quint32(packet.data.size());
                audio.append(packet);
            }
        }
        // 20 ms apart, the first two from before the first picture.
        for (int i = 0; i < audio.size(); ++i)
            audio[i].header.ptsUs = origin + (i - 2) * 20000;

        const QString path = m_dir.filePath(name);
        Recorder rec;
        QString error;
        const QSize size(int(m_h264.meta.width), int(m_h264.meta.height));
        QVERIFY2(rec.open(path, m_h264.meta.codecId, size, Container(container), &error, true), qPrintable(error));
        QVERIFY(!rec.hasAudio());
        // Five video packets before the audio parameters are known: none may be lost.
        for (int i = 0; i < 5; ++i)
            QVERIFY2(rec.write(m_h264.packets.at(i), &error), qPrintable(error));
        QCOMPARE(rec.packetsWritten(), 0);
        QVERIFY2(rec.writeAudio(audio.first(), &error), qPrintable(error));   // no stream yet: ignored
        QVERIFY2(rec.setAudio(opus ? proto::kCodecOpus : proto::kCodecRaw, extradata, &error), qPrintable(error));
        QVERIFY(rec.hasAudio());
        QVERIFY(rec.packetsWritten() >= 3);   // written one late
        for (const proto::Packet& packet : std::as_const(audio))
            QVERIFY2(rec.writeAudio(packet, &error), qPrintable(error));
        for (qsizetype i = 5; i < m_h264.packets.size(); ++i)
            QVERIFY2(rec.write(m_h264.packets.at(i), &error), qPrintable(error));
        QVERIFY2(rec.close(&error), qPrintable(error));
        QCOMPARE(rec.packetsWritten(), 82);
        QCOMPARE(rec.audioPacketsWritten(), 49);
        QCOMPARE(rec.audioNote(), QString());

        const Probe p = probe(path);
        QVERIFY2(p.error.isEmpty(), qPrintable(p.error));
        QCOMPARE(p.streams, 2);
        QCOMPARE(p.codec, AV_CODEC_ID_H264);
        QCOMPARE(p.packets, 82);
        QCOMPARE(p.audioCodec, opus ? AV_CODEC_ID_OPUS : AV_CODEC_ID_PCM_S16LE);
        QCOMPARE(p.audioPackets, 49);
        QVERIFY2(qAbs(p.firstAudioS) < 0.012, qPrintable(QString::number(p.firstAudioS)));
        QVERIFY2(qAbs(p.lastAudioS - 0.96) < 0.012, qPrintable(QString::number(p.lastAudioS)));
    }

    // The file begins with the first key frame: a rotation while the recorder still waits for the
    // audio parameters must not replace that key frame's parameter sets in the header.
    void rotation_while_waiting_for_audio_keeps_the_first_config()
    {
        const QString path = m_dir.filePath(QStringLiteral("audio-late-rotation.mkv"));
        Recorder rec;
        QString error;
        QVERIFY2(rec.open(path, m_h264.meta.codecId, kPortrait, Container::Mkv, &error, true), qPrintable(error));
        // Config, a P frame (dropped, and the in-band copy of the config with it), key frame, ...
        QList<int> order{0, 2, 1};
        for (int i = 2; i < m_h264.packets.size(); ++i)   // ... 13 is the landscape config
            order << i;
        for (int i : std::as_const(order)) {
            if (i == 20)
                QVERIFY2(rec.setAudio(0, {}, &error), qPrintable(error));
            QVERIFY2(rec.write(m_h264.packets.at(i), &error), qPrintable(error));
        }
        QVERIFY2(rec.close(&error), qPrintable(error));
        QCOMPARE(rec.droppedPackets(), 1);
        const Probe p = probe(path);
        QVERIFY2(p.error.isEmpty(), qPrintable(p.error));
        QCOMPARE(p.packets, 82);
        QCOMPARE(p.frameSizes.first(), kPortrait);
        QVERIFY2(p.frameSizes.size() >= 80, qPrintable(QString::number(p.frameSizes.size())));
    }

    // No sound in the file, and the reason, when the container cannot hold it or audio never came.
    void audio_that_cannot_be_recorded_leaves_the_video()
    {
        const QSize size(int(m_h264.meta.width), int(m_h264.meta.height));
        QString error;
        {   // uncompressed sound and .mp4
            const QString path = m_dir.filePath(QStringLiteral("audio-raw.mp4"));
            Recorder rec;
            QVERIFY2(rec.open(path, m_h264.meta.codecId, size, Container::Mp4, &error, true), qPrintable(error));
            QVERIFY2(rec.setAudio(proto::kCodecRaw, {}, &error), qPrintable(error));
            QVERIFY(!rec.hasAudio());
            QVERIFY(rec.audioNote().contains(QStringLiteral(".mkv")));
            for (const proto::Packet& packet : std::as_const(m_h264.packets))
                QVERIFY2(rec.write(packet, &error), qPrintable(error));
            QVERIFY2(rec.close(&error), qPrintable(error));
            const Probe p = probe(path);
            QCOMPARE(p.streams, 1);
            QCOMPARE(p.packets, 82);
        }
        {   // the stream ends while the recorder still waits for setAudio()
            const QString path = m_dir.filePath(QStringLiteral("audio-never.mkv"));
            Recorder rec;
            QVERIFY2(rec.open(path, m_h264.meta.codecId, size, Container::Mkv, &error, true), qPrintable(error));
            for (const proto::Packet& packet : std::as_const(m_h264.packets))
                QVERIFY2(rec.write(packet, &error), qPrintable(error));
            QCOMPARE(rec.packetsWritten(), 0);
            QVERIFY2(rec.close(&error), qPrintable(error));
            QCOMPARE(rec.packetsWritten(), 82);
            QVERIFY(!rec.audioNote().isEmpty());
            const Probe p = probe(path);
            QCOMPARE(p.streams, 1);
            QCOMPARE(p.packets, 82);
        }
        {   // the device has no audio after all
            const QString path = m_dir.filePath(QStringLiteral("audio-none.mkv"));
            Recorder rec;
            QVERIFY2(rec.open(path, m_h264.meta.codecId, size, Container::Mkv, &error, true), qPrintable(error));
            QVERIFY2(rec.setAudio(0, {}, &error), qPrintable(error));
            for (const proto::Packet& packet : std::as_const(m_h264.packets))
                QVERIFY2(rec.write(packet, &error), qPrintable(error));
            QVERIFY2(rec.close(&error), qPrintable(error));
            QCOMPARE(rec.audioNote(), QString());
            QCOMPARE(probe(path).streams, 1);
        }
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
