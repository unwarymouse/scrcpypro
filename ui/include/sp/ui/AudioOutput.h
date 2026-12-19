#pragma once

#include "sp/audio/AudioResampler.h"

#include <QByteArray>
#include <QElapsedTimer>
#include <QObject>
#include <QString>

#include <memory>

class QAudioSink;
class QIODevice;
class QMediaDevices;

namespace sp::ui {

// Plays a session's PCM (signed 16-bit little endian, interleaved stereo) on the PC's default
// audio output. GUI thread.
//
// The device and the PC run on separate clocks, so the sound is played a little faster or slower
// (at most kMaxCorrection, through an AudioResampler) to keep about kTargetMs waiting in the
// sink: enough to ride out uneven arrival, little enough to stay with the picture. When the sink
// runs dry it is refilled with kTargetMs of silence first (one gap instead of a stutter); the
// sink holds at most kBufferMs and what does not fit is dropped, so a stall can never build up
// more delay than that. stop() logs how it went. Without an output device, or when the device
// refuses the format, start() logs why once and write() does nothing. When the PC's default output
// changes (headphones plugged in or out) or the device in use goes away, the sound moves to the
// new default output. A sink that stops by itself with no such change (the device's format was
// changed in the sound settings, the audio service restarted) is opened again, at once and then
// every kReopenMs until it works.
class AudioOutput : public QObject {
    Q_OBJECT
public:
    static constexpr int kBufferMs = 200;
    static constexpr int kTargetMs = 60;
    static constexpr int kReopenMs = 2000;
    static constexpr double kMaxCorrection = 0.005;   // reached at 20 ms off the target

    // The resampling ratio for a (smoothed) amount of sound waiting in the sink: 1 at kTargetMs,
    // above 1 (faster) with more waiting, below 1 with less.
    static double ratioFor(double bufferedMs);

    explicit AudioOutput(QObject* parent = nullptr);
    ~AudioOutput() override;

    bool isPlaying() const;          // a sink is open
    QString deviceName() const;      // the output of the last start() ("" when the PC has none)
    bool isMuted() const;
    qint64 droppedBytes() const;     // since start()
    int underruns() const;           // times the sink ran dry since start()

public slots:
    void start(int sampleRate, int channels);   // replaces a running sink
    void write(const QByteArray& pcm);
    void stop();
    void setMuted(bool muted);       // kept across start()/stop()

signals:
    void log(const QString& line);

private:
    void openSink();             // on the default output, for m_sampleRate / m_channels
    void reopenLostSink();
    void followDefaultOutput();  // outputs changed: reopen when the default is another or ours failed

    QMediaDevices* m_devices;        // output changes
    std::unique_ptr<QAudioSink> m_sink;
    QIODevice* m_device = nullptr;   // the sink's push device
    int m_frameBytes = 4;
    bool m_muted = false;
    bool m_warned = false;           // one "no audio output" line per object
    QString m_deviceName;
    QByteArray m_deviceId;           // the output the sink was opened for
    bool m_lost = false;             // the sink stopped by itself and is not open again yet
    QElapsedTimer m_reopenClock;     // since the last attempt to open it again
    bool m_active = false;           // between start() and stop()
    int m_channels = 2;
    qint64 m_dropped = 0;
    qint64 m_written = 0;
    int m_underruns = 0;
    int m_sampleRate = 48000;
    double m_levelMs = 0;            // smoothed sound waiting in the sink
    AudioResampler m_resampler;
};

} // namespace sp::ui
