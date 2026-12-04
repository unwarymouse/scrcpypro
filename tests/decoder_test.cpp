#include "sp/VideoFrame.h"
#include "sp/protocol/Constants.h"
#include "sp/protocol/FrameHeader.h"
#include "sp/video/Decoder.h"
#include "sp/video/FrameMailbox.h"

extern "C" {
#include <libavutil/log.h>
#include <libavutil/pixfmt.h>
}

#include <QFile>
#include <QImage>
#include <QRandomGenerator>
#include <QSet>
#include <QtTest>

#include <algorithm>

using namespace sp;

namespace {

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

// Merges and decodes every packet; false on an open or decode error.
bool decodeAll(const Capture& capture, QList<VideoFrame>* frames, QString* error)
{
    Decoder decoder;
    if (!decoder.open(capture.meta.codecId, QSize(int(capture.meta.width), int(capture.meta.height)), error))
        return false;
    proto::PacketMerger merger;
    for (proto::Packet packet : capture.packets) {
        if (!merger.merge(packet))
            continue;
        if (!decoder.decode(packet, [&](const VideoFrame& f) { frames->append(f); }, error))
            return false;
    }
    return true;
}

VideoFrame tinyFrame(qint64 ptsUs)
{
    VideoFrame f;
    f.width = 2;
    f.height = 2;
    f.planes = {QByteArray(4, '\x10'), QByteArray(1, '\x80'), QByteArray(1, '\x80')};
    f.strides = {2, 1, 1};
    f.ptsUs = ptsUs;
    return f;
}

void verifyLayout(const VideoFrame& f)
{
    QVERIFY(f.isValid());
    const int cw = (f.width + 1) / 2, ch = (f.height + 1) / 2;
    QCOMPARE(f.strides[0], f.width);
    QCOMPARE(f.strides[1], cw);
    QCOMPARE(f.strides[2], cw);
    QCOMPARE(f.planes[0].size(), qsizetype(f.strides[0]) * f.height);
    QCOMPARE(f.planes[1].size(), qsizetype(f.strides[1]) * ch);
    QCOMPARE(f.planes[2].size(), qsizetype(f.strides[2]) * ch);
}

} // namespace

class DecoderTest : public QObject
{
    Q_OBJECT

private slots:
    void initTestCase()
    {
        av_log_set_level(AV_LOG_QUIET); // pristine output: the garbage case makes libavcodec complain
    }

    // ---- FrameMailbox ---------------------------------------------------------------------

    void mailbox_push_take()
    {
        FrameMailbox box;
        QVERIFY(!box.take().has_value());
        QVERIFY(box.push(tinyFrame(1)));
        const std::optional<VideoFrame> f = box.take();
        QVERIFY(f.has_value());
        QCOMPARE(f->ptsUs, 1);
        QVERIFY(!box.take().has_value());
        QVERIFY(box.push(tinyFrame(2)));   // previous one was consumed -> wake again
        QCOMPARE(box.skipped(), 0);
    }

    void mailbox_overwrite()
    {
        FrameMailbox box;
        QVERIFY(box.push(tinyFrame(1)));
        QVERIFY(!box.push(tinyFrame(2)));  // wake-up already pending
        QCOMPARE(box.skipped(), 1);
        const std::optional<VideoFrame> f = box.take();
        QVERIFY(f.has_value());
        QCOMPARE(f->ptsUs, 2);
        QVERIFY(!box.take().has_value());
    }

    // ---- Decoder ----------------------------------------------------------------------------

    void decode_fixture()
    {
        Capture capture;
        QList<VideoFrame> frames;
        QString error;
        QVERIFY2(loadCapture("scrcpy-3.3.4-h264-480p.bin", &capture, &error), qPrintable(error));
        QCOMPARE(capture.meta.codecId, proto::kCodecH264);
        QVERIFY2(decodeAll(capture, &frames, &error), qPrintable(error));

        const auto configs = std::count_if(capture.packets.cbegin(), capture.packets.cend(),
                                           [](const proto::Packet& p) { return p.header.config; });
        QCOMPARE(configs, 3);   // initial + two rotations (packets 0, 13, 67)
        QCOMPARE(frames.size(), 82);
        const QSize metaSize(int(capture.meta.width), int(capture.meta.height));
        QCOMPARE(frames.first().size(), metaSize);
        QCOMPARE(frames.first().ptsUs, capture.packets.at(1).header.ptsUs);   // packet 0 is CONFIG
        for (const VideoFrame& f : frames) {
            verifyLayout(f);
            if (QTest::currentTestFailed())
                return;
        }

        // Runs of equal frame sizes, e.g. "216x480*12 480x216*53 216x480*17".
        QStringList runs;
        QSize runSize;
        int runLength = 0;
        const auto closeRun = [&] {
            if (runLength > 0)
                runs << QStringLiteral("%1x%2*%3").arg(runSize.width()).arg(runSize.height()).arg(runLength);
        };
        for (const VideoFrame& f : frames) {
            if (f.size() != runSize) {
                closeRun();
                runSize = f.size();
                runLength = 0;
            }
            ++runLength;
        }
        closeRun();
        QCOMPARE(runs.join(u' '), QStringLiteral("216x480*12 480x216*53 216x480*17"));
    }

    // Hardware decoding must give the same pictures as software, whether this machine has a GPU
    // decoder (frames come from it), has none, or the GPU refuses the stream (software fallback).
    void hardware_decode_matches_software()
    {
        for (const char* name : {"scrcpy-3.3.4-h264-480p.bin", "scrcpy-3.3.4-h265-480p.bin"}) {
            Capture capture;
            QList<VideoFrame> software, hardware;
            QString error;
            QVERIFY2(loadCapture(name, &capture, &error), qPrintable(error));
            QVERIFY2(decodeAll(capture, &software, &error), qPrintable(error));

            Decoder decoder;
            const QSize size(int(capture.meta.width), int(capture.meta.height));
            QVERIFY2(decoder.open(capture.meta.codecId, size, &error, true), qPrintable(error));
            proto::PacketMerger merger;
            for (proto::Packet packet : capture.packets) {
                if (!merger.merge(packet))
                    continue;
                QVERIFY2(decoder.decode(packet, [&](const VideoFrame& f) { hardware.append(f); }, &error), qPrintable(error));
            }
            qInfo().noquote() << QStringLiteral("%1: hardware decoder \"%2\", %3 of %4 frames from the GPU")
                                     .arg(QLatin1String(name), decoder.hardwareName())
                                     .arg(decoder.hardwareFrames()).arg(hardware.size());
            QVERIFY(decoder.hardwareFrames() <= quint64(hardware.size()));
            if (decoder.hardwareName().isEmpty())
                QCOMPARE(decoder.hardwareFrames(), quint64(0));
            QCOMPARE(hardware.size(), software.size());
            for (qsizetype i = 0; i < software.size(); ++i) {
                const VideoFrame& s = software.at(i);
                const VideoFrame& h = hardware.at(i);
                verifyLayout(h);
                QCOMPARE(h.size(), s.size());
                QCOMPARE(h.ptsUs, s.ptsUs);
                QCOMPARE(h.matrix, s.matrix);
                QCOMPARE(h.fullRange, s.fullRange);
                // GPU decoders are bit-exact for these codecs in practice; allow a small error.
                for (int plane = 0; plane < 3; ++plane) {
                    qint64 diff = 0;
                    const QByteArray& a = s.planes[size_t(plane)];
                    const QByteArray& b = h.planes[size_t(plane)];
                    QCOMPARE(b.size(), a.size());
                    for (qsizetype k = 0; k < a.size(); ++k)
                        diff += qAbs(int(uchar(a.at(k))) - int(uchar(b.at(k))));
                    QVERIFY2(double(diff) / double(a.size()) < 2.0,
                             qPrintable(QStringLiteral("%1 frame %2 plane %3: mean difference %4")
                                            .arg(QLatin1String(name)).arg(i).arg(plane).arg(double(diff) / double(a.size()))));
                }
                if (QTest::currentTestFailed())
                    return;
            }
        }
    }

    void decode_h265_fixture()
    {
        Capture capture;
        QList<VideoFrame> frames;
        QString error;
        QVERIFY2(loadCapture("scrcpy-3.3.4-h265-480p.bin", &capture, &error), qPrintable(error));
        QCOMPARE(capture.meta.codecId, proto::kCodecH265);
        QVERIFY2(decodeAll(capture, &frames, &error), qPrintable(error));
        QCOMPARE(frames.size(), 11);
        QCOMPARE(frames.first().size(), QSize(216, 480));
        for (const VideoFrame& f : frames) {
            verifyLayout(f);
            if (QTest::currentTestFailed())
                return;
        }
        const QImage image = Decoder::toImage(frames.first());
        QVERIFY(!image.isNull());
        QCOMPARE(image.size(), QSize(216, 480));
        QSet<QRgb> colours;   // a real screen, not a blank conversion
        for (int y = 0; y < image.height(); y += 8)
            for (int x = 0; x < image.width(); x += 8)
                colours.insert(image.pixel(x, y));
        QVERIFY(colours.size() > 1);
    }

    void decode_av1_rejected()
    {
        Decoder decoder;
        QString error;
        QVERIFY(!decoder.open(proto::kCodecAV1, QSize(216, 480), &error));
        QCOMPARE(error, QStringLiteral("av1 not supported in v1"));
    }

    void to_image()
    {
        Capture capture;
        QList<VideoFrame> frames;
        QString error;
        QVERIFY2(loadCapture("scrcpy-3.3.4-h264-480p.bin", &capture, &error), qPrintable(error));
        QVERIFY2(decodeAll(capture, &frames, &error), qPrintable(error));
        QVERIFY(!frames.isEmpty());
        const QImage image = Decoder::toImage(frames.first());
        QVERIFY(!image.isNull());
        QCOMPARE(image.size(), frames.first().size());
        QCOMPARE(image.format(), QImage::Format_RGB32);
        QCOMPARE(qAlpha(image.pixel(0, 0)), 255);
        QSet<QRgb> colours;   // a real screen, not a blank conversion
        for (int y = 0; y < image.height(); y += 8)
            for (int x = 0; x < image.width(); x += 8)
                colours.insert(image.pixel(x, y));
        QVERIFY(colours.size() > 1);
    }

    void to_image_honours_matrix_and_range()
    {
        const auto pixel = [](uchar y, uchar u, uchar v, VideoFrame::ColorMatrix m, bool full) {
            VideoFrame f;
            f.width = f.height = 16;
            f.planes = {QByteArray(16 * 16, char(y)), QByteArray(8 * 8, char(u)), QByteArray(8 * 8, char(v))};
            f.strides = {16, 8, 8};
            f.matrix = m;
            f.fullRange = full;
            return Decoder::toImage(f).pixel(8, 8);
        };
        const auto near = [](QRgb c, int r, int g, int b) {
            return qAbs(qRed(c) - r) <= 3 && qAbs(qGreen(c) - g) <= 3 && qAbs(qBlue(c) - b) <= 3;
        };
        using M = VideoFrame::ColorMatrix;
        // Y 235 is white in limited range and a light grey in full range.
        QRgb c = pixel(235, 128, 128, M::Bt709, false);
        QVERIFY2(near(c, 255, 255, 255), qPrintable(QString::number(c, 16)));
        c = pixel(235, 128, 128, M::Bt709, true);
        QVERIFY2(near(c, 235, 235, 235), qPrintable(QString::number(c, 16)));
        // Pure red, limited range: BT.709 is Y'CbCr 63/102/240, BT.601 81/90/240.
        c = pixel(63, 102, 240, M::Bt709, false);
        QVERIFY2(near(c, 255, 0, 0), qPrintable(QString::number(c, 16)));
        c = pixel(81, 90, 240, M::Bt601, false);
        QVERIFY2(near(c, 255, 0, 0), qPrintable(QString::number(c, 16)));
        c = pixel(63, 102, 240, M::Bt601, false);
        QVERIFY2(!near(c, 255, 0, 0), qPrintable(QString::number(c, 16)));   // the matrix matters
    }

    void frame_colour_from_avframe()
    {
        using M = VideoFrame::ColorMatrix;
        // Unspecified stays BT.709 limited (what the shader always did).
        Decoder::FrameColor c = Decoder::frameColor(AVCOL_SPC_UNSPECIFIED, AVCOL_RANGE_UNSPECIFIED, AV_PIX_FMT_YUV420P, false);
        QCOMPARE(c.matrix, M::Bt709);
        QVERIFY(!c.fullRange);
        c = Decoder::frameColor(AVCOL_SPC_BT709, AVCOL_RANGE_MPEG, AV_PIX_FMT_YUV420P, false);
        QCOMPARE(c.matrix, M::Bt709);
        QVERIFY(!c.fullRange);
        for (int spc : {int(AVCOL_SPC_BT470BG), int(AVCOL_SPC_SMPTE170M)}) {
            c = Decoder::frameColor(spc, AVCOL_RANGE_MPEG, AV_PIX_FMT_YUV420P, false);
            QCOMPARE(c.matrix, M::Bt601);
            QVERIFY(!c.fullRange);
        }
        c = Decoder::frameColor(AVCOL_SPC_SMPTE170M, AVCOL_RANGE_JPEG, AV_PIX_FMT_YUV420P, false);
        QCOMPARE(c.matrix, M::Bt601);
        QVERIFY(c.fullRange);
        // A YUVJ format is full range by definition...
        c = Decoder::frameColor(AVCOL_SPC_UNSPECIFIED, AVCOL_RANGE_UNSPECIFIED, AV_PIX_FMT_YUVJ420P, false);
        QVERIFY(c.fullRange);
        // ...but swscale converts YUVJ to limited-range YUV420P; other formats keep their range.
        c = Decoder::frameColor(AVCOL_SPC_UNSPECIFIED, AVCOL_RANGE_JPEG, AV_PIX_FMT_YUVJ420P, true);
        QVERIFY(!c.fullRange);
        c = Decoder::frameColor(AVCOL_SPC_UNSPECIFIED, AVCOL_RANGE_JPEG, AV_PIX_FMT_NV12, true);
        QVERIFY(c.fullRange);
    }

    void decoded_frames_carry_their_colour()
    {
        Capture capture;
        QList<VideoFrame> frames;
        QString error;
        QVERIFY2(loadCapture("scrcpy-3.3.4-h264-480p.bin", &capture, &error), qPrintable(error));
        QVERIFY2(decodeAll(capture, &frames, &error), qPrintable(error));
        QVERIFY(!frames.isEmpty());
        // One stream, one colour description: every frame agrees with the first.
        for (const VideoFrame& f : frames) {
            QCOMPARE(f.matrix, frames.first().matrix);
            QCOMPARE(f.fullRange, frames.first().fullRange);
        }
    }

    void decoder_capabilities()
    {
        // This FFmpeg build has both (the bundle's LGPL build does too).
        QCOMPARE(Decoder::available(proto::kCodecH264), true);
        QCOMPARE(Decoder::available(proto::kCodecH265), true);
        QCOMPARE(Decoder::available(proto::kCodecAV1), false);   // not supported in-app, whatever FFmpeg has
        QCOMPARE(Decoder::capabilities(), QStringLiteral("h264 available, h265 available"));
    }

    void decode_garbage_returns_false()
    {
        Decoder decoder;
        QString error;
        QVERIFY(decoder.open(proto::kCodecH264, QSize(216, 480), &error));
        QRandomGenerator rng(42);
        proto::Packet packet;
        packet.data.resize(4096);
        rng.fillRange(reinterpret_cast<quint32*>(packet.data.data()), packet.data.size() / 4);
        packet.header.keyFrame = true;
        packet.header.ptsUs = 1000;
        packet.header.size = quint32(packet.data.size());
        int frames = 0;
        bool ok = true;
        try {
            ok = decoder.decode(packet, [&](const VideoFrame&) { ++frames; }, &error);
        } catch (...) {
            QFAIL("decode threw");
        }
        QVERIFY(!ok || frames == 0);
        if (!ok)
            QVERIFY(!error.isEmpty());
    }
};

QTEST_GUILESS_MAIN(DecoderTest)
#include "decoder_test.moc"
