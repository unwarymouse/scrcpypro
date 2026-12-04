#include "sp/Version.h"
#include "sp/VideoFrame.h"

#include <QDir>
#include <QFileInfo>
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

    // SP_THIRD_PARTY_DIR (cmake/FindFFmpeg.cmake) resolved to the SDK downloads: <repo>/third_party
    // in the main checkout, $SCRCPY_PRO_THIRD_PARTY in a git worktree.
    void third_party_dir_resolved()
    {
        const QString dir = QStringLiteral(SP_THIRD_PARTY_DIR);
#ifndef Q_OS_WIN
        if (dir.isEmpty())
            QSKIP("no SP_THIRD_PARTY_DIR: FFmpeg comes from pkg-config");
#endif
        QVERIFY2(!dir.isEmpty(), "SP_THIRD_PARTY_DIR is empty");
        QVERIFY2(QFileInfo(dir).isDir(), qPrintable(dir));
#ifdef Q_OS_WIN   // elsewhere FFmpeg comes from pkg-config and the folder holds only adb and the server
        QVERIFY2(QFileInfo(QDir(dir).filePath(QStringLiteral("ffmpeg"))).isDir(), qPrintable(dir));
#endif
    }
};

QTEST_MAIN(SmokeTest)
#include "smoke_test.moc"
