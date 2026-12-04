#pragma once

#include <QByteArray>
#include <QObject>
#include <QString>

#include <memory>

class QAudioSink;
class QIODevice;

namespace sp::ui {

// Plays a session's PCM (signed 16-bit little endian, interleaved) on the PC's default audio
// output. GUI thread. The sink's buffer holds kBufferMs of sound; what does not fit is dropped,
// so a stall can never build up more delay than that. Without an output device, or when the
// device refuses the format, start() logs why once and write() does nothing.
class AudioOutput : public QObject {
    Q_OBJECT
public:
    static constexpr int kBufferMs = 200;

    explicit AudioOutput(QObject* parent = nullptr);
    ~AudioOutput() override;

    bool isPlaying() const;          // a sink is open
    bool isMuted() const;
    qint64 droppedBytes() const;     // since start()

public slots:
    void start(int sampleRate, int channels);   // replaces a running sink
    void write(const QByteArray& pcm);
    void stop();
    void setMuted(bool muted);       // kept across start()/stop()

signals:
    void log(const QString& line);

private:
    std::unique_ptr<QAudioSink> m_sink;
    QIODevice* m_device = nullptr;   // the sink's push device
    int m_frameBytes = 4;
    bool m_muted = false;
    bool m_warned = false;           // one "no audio output" line per object
    qint64 m_dropped = 0;
};

} // namespace sp::ui
