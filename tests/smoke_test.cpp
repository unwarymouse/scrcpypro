#include "sp/Version.h"
#include "sp/VideoFrame.h"

#include <QtTest>

extern "C" {
#include <libavcodec/avcodec.h>
}

class SmokeTest : public QObject
{
    Q_OBJECT

private slots:
    void test_version()
    {
        QCOMPARE(QString(sp::kServerVersion), QStringLiteral("3.3.4"));
    }

    void test_videoframe_invalid_by_default()
    {
        const sp::VideoFrame frame;
        QVERIFY(!frame.isValid());
        QCOMPARE(frame.size(), QSize(0, 0));
    }

    void test_ffmpeg_h264_decoder_present()
    {
        QVERIFY(avcodec_find_decoder(AV_CODEC_ID_H264) != nullptr);
        QVERIFY(avcodec_find_decoder(AV_CODEC_ID_HEVC) != nullptr);
    }
};

QTEST_MAIN(SmokeTest)
#include "smoke_test.moc"
