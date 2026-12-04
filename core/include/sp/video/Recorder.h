#pragma once

#include "sp/protocol/FrameHeader.h"

#include <QByteArray>
#include <QList>
#include <QSize>
#include <QString>

struct AVFormatContext;
struct AVPacket;

namespace sp {

// libavformat muxer for the raw H.264/H.265 stream, and optionally the device's audio, into .mkv
// or .mp4, mirroring scrcpy's app/src/recorder.c (minus its own thread: the session calls it from
// the readers).
//
//  - Feed EVERY raw packet in stream order, config packets included, as received (before the
//    PacketMerger). The first config packet becomes the stream's extradata; the header is written
//    at the first key frame after it. Packets before that cannot be decoded and are dropped
//    (droppedPackets()): a recording that starts mid-stream begins at the next config + key frame.
//  - Later config packets (rotation, encoder restart) are not written as packets: like scrcpy
//    they are prepended to the next packet, so the new SPS travels in-band.
//  - Time base 1/1000000 (µs); pts/dts = packet pts minus the first written packet's pts, kept
//    strictly increasing. A packet is written once the next one arrives (its duration =
//    next pts - pts); the last one gets 100 ms at close().
//
//  - Audio (open() with expectAudio): the header needs the audio codec's parameters, so it waits
//    for setAudio(); video from the first key frame on is kept in memory meanwhile (up to
//    kMaxPendingBytes, then the file goes on without sound). Audio shares the video's time origin
//    (the device stamps both from one clock); sound from before the first key frame is dropped.
//    Opus goes into either container, raw PCM into .mkv only.
//
// Not thread-safe: one thread at a time (the session serialises its calls with a mutex).
class Recorder {
public:
    enum class Container { Mkv, Mp4 };

    static constexpr qint64 kLastPacketDurationUs = 100000;   // scrcpy's arbitrary last duration
    static constexpr qint64 kMaxPendingBytes = 32 << 20;      // video kept while waiting for setAudio()

    Recorder() = default;
    ~Recorder();   // close() (the result is lost: call close() yourself to see it)
    Recorder(const Recorder&) = delete;
    Recorder& operator=(const Recorder&) = delete;

    // Creates the file (and the muxer). H.264/H.265 only; `initialSize` goes into the stream's
    // parameters (players read the real size from the SPS). false + text: unsupported codec, no
    // muxer, the file cannot be created. Reopening an open recorder closes it first.
    // `expectAudio`: setAudio() will follow (see the class comment).
    bool open(const QString& path, quint32 codecId, QSize initialSize, Container c, QString* error,
              bool expectAudio = false);

    // The audio stream's codec (proto::kCodecOpus with its OpusHead, proto::kCodecRaw) or 0 for
    // "no audio after all". Only the first call after an open() with expectAudio counts. Writes the
    // header and the waiting video when a key frame has arrived; false + text as write().
    bool setAudio(quint32 codecId, const QByteArray& extradata, QString* error);
    // One sound packet as received (config packets are ignored). true and nothing written while
    // there is no audio stream or no header yet.
    bool writeAudio(const proto::Packet& raw, QString* error);
    bool hasAudio() const;         // an audio stream is (or will be) in the file
    QString audioNote() const;     // why there is none although audio was offered, else ""

    // See the class comment. false + text on a mux error; the recorder is then closed. A failed
    // header removes the file; a later write error leaves what was written, without a trailer.
    bool write(const proto::Packet& raw, QString* error);

    // Writes the held-back packet and the trailer, closes the file. When nothing was written (no
    // key frame arrived) the empty file is removed. Safe to call twice and when not open (true).
    bool close(QString* error);

    qint64 bytesWritten() const;   // file size so far (kept after close)
    int packetsWritten() const;    // video packets handed to the muxer (kept after close)
    int audioPacketsWritten() const;
    int droppedPackets() const;    // packets before the first config + key frame
    bool isOpen() const;
    QString path() const;          // the last open() path

    // "<dir>/scrcpy-<serial>-<yyyy-MM-dd_HH-mm-ss>.<mkv|mp4>"; characters a file name cannot
    // hold (":" of ip:port, "\\/*?\"<>|") become "-".
    static QString suggestedName(const QString& dir, const QString& serial, Container c);
    // attempt <= 0: `base`; else "<dir>/<name>-reconnect<attempt>.<ext>", with "-2", "-3", ...
    // before the extension while a file of that name exists.
    static QString pathForAttempt(const QString& base, int attempt);
    // ".mp4" (any case) -> Mp4, anything else -> Mkv.
    static Container containerForPath(const QString& path);

private:
    bool writeHeader(QString* error);
    bool writeVideo(const proto::Packet& merged, QString* error);
    bool writeHeld(qint64 durationUs, QString* error);
    bool flushPending(QString* error);
    void fail();      // release() and, before the header, remove the stub file
    void release();   // frees the muxer and closes the file, no trailer

    AVFormatContext* m_ctx = nullptr;
    AVPacket* m_held = nullptr;   // the last packet, waiting for the next one's pts
    QString m_path;
    proto::PacketMerger m_merger;
    QByteArray m_extradata;       // the latest config before the header
    bool m_headerWritten = false;
    qint64 m_ptsOrigin = 0;
    qint64 m_lastPts = -1;        // last written video pts, in the muxer's time base (reset by open())
    qint64 m_lastAudioPts = -1;
    Container m_container = Container::Mkv;
    bool m_expectAudio = false;   // open() said setAudio() follows
    bool m_audioKnown = false;    // setAudio() was called (or is no longer waited for)
    int m_audioStream = -1;       // its stream index, -1 without audio
    quint32 m_audioCodec = 0;
    QString m_audioNote;
    QList<proto::Packet> m_pending;   // merged video waiting for setAudio()
    qint64 m_pendingBytes = 0;
    int m_audioPackets = 0;
    qint64 m_bytes = 0;
    int m_packets = 0;
    int m_dropped = 0;
};

} // namespace sp
