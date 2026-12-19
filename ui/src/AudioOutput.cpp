#include "sp/ui/AudioOutput.h"

#include <QAudioDevice>
#include <QAudioFormat>
#include <QAudioSink>
#include <QIODevice>
#include <QMediaDevices>

#include <algorithm>

namespace sp::ui {

AudioOutput::AudioOutput(QObject* parent)
    : QObject(parent)
    , m_devices(new QMediaDevices(this))
{
    // A sink plays on the device it was opened for and stops for good (IOError) when that device
    // goes; it never follows the system's default output.
    connect(m_devices, &QMediaDevices::audioOutputsChanged, this, &AudioOutput::followDefaultOutput);
}

AudioOutput::~AudioOutput()
{
    stop();
}

bool AudioOutput::isPlaying() const
{
    return m_device != nullptr;
}

QString AudioOutput::deviceName() const
{
    return m_deviceName;
}

bool AudioOutput::isMuted() const
{
    return m_muted;
}

qint64 AudioOutput::droppedBytes() const
{
    return m_dropped;
}

int AudioOutput::underruns() const
{
    return m_underruns;
}

double AudioOutput::ratioFor(double bufferedMs)
{
    return 1.0 + std::clamp((bufferedMs - kTargetMs) / 4000.0, -kMaxCorrection, kMaxCorrection);
}

void AudioOutput::start(int sampleRate, int channels)
{
    stop();
    m_dropped = 0;
    m_written = 0;
    m_underruns = 0;
    m_sampleRate = sampleRate;
    m_channels = channels;
    m_active = true;
    openSink();
}

// The default output, for the current m_sampleRate / m_channels. Counters stay as they are.
void AudioOutput::openSink()
{
    const int sampleRate = m_sampleRate, channels = m_channels;
    m_lost = false;
    m_levelMs = kTargetMs;
    m_resampler.reset();
    const auto warn = [this](const QString& why) {
        if (!m_warned)
            emit log(QStringLiteral("audio: %1; the mirror stays silent").arg(why));
        m_warned = true;
    };
    const QAudioDevice output = QMediaDevices::defaultAudioOutput();
    m_deviceName = output.isNull() ? QString() : output.description();
    m_deviceId = output.isNull() ? QByteArray() : output.id();
    if (output.isNull())
        return warn(QStringLiteral("this PC has no audio output device"));

    QAudioFormat format;
    format.setSampleRate(sampleRate);
    format.setChannelCount(channels);
    format.setSampleFormat(QAudioFormat::Int16);
    m_frameBytes = format.bytesPerFrame();
    if (m_frameBytes <= 0)
        return warn(QStringLiteral("unusable format %1 Hz, %2 channels").arg(sampleRate).arg(channels));

    m_sink = std::make_unique<QAudioSink>(output, format);
    m_sink->setBufferSize(format.bytesForDuration(qint64(kBufferMs) * 1000));
    m_sink->setVolume(m_muted ? 0.0 : 1.0);
    m_device = m_sink->start();
    if (!m_device || m_sink->error() != QAudio::NoError) {
        m_device = nullptr;
        m_sink.reset();
        return warn(QStringLiteral("could not open \"%1\" for %2 Hz, %3 channels")
                        .arg(output.description()).arg(sampleRate).arg(channels));
    }
}

// A sink whose device failed is stopped for good, and its push device is gone with it.
void AudioOutput::reopenLostSink()
{
    if (m_reopenClock.isValid() && m_reopenClock.elapsed() < kReopenMs)
        return;
    m_reopenClock.start();
    m_device = nullptr;
    m_sink.reset();
    openSink();
    m_lost = !m_device;
}

void AudioOutput::write(const QByteArray& pcm)
{
    if (m_active && (m_lost || (m_sink && m_sink->state() == QAudio::StoppedState)))
        reopenLostSink();
    if (!m_device || m_sink->state() == QAudio::StoppedState || m_frameBytes != 4)   // the resampler is stereo 16-bit only
        return;
    const double msPerByte = 1000.0 / (double(m_sampleRate) * m_frameBytes);
    const qint64 queued = std::max<qint64>(0, m_sink->bufferSize() - m_sink->bytesFree());
    if (m_sink->state() == QAudio::IdleState || queued == 0) {
        // Dry (the start, or the sound arrived late): silence first, so what follows has a cushion.
        if (m_written > 0)
            ++m_underruns;
        const QByteArray silence(qint64(kTargetMs) * m_sampleRate / 1000 * m_frameBytes, 0);
        m_device->write(silence.constData(), std::min<qint64>(silence.size(), m_sink->bytesFree()));
        m_levelMs = kTargetMs;
    } else {
        m_levelMs += (double(queued) * msPerByte - m_levelMs) * 0.05;   // about half a second of smoothing
    }
    const QByteArray out = m_resampler.process(pcm.left(pcm.size() - pcm.size() % m_frameBytes), ratioFor(m_levelMs));
    qint64 room = m_sink->bytesFree();
    room -= room % m_frameBytes;
    const qint64 n = std::min<qint64>(room, out.size());
    const qint64 written = n > 0 ? std::max<qint64>(0, m_device->write(out.constData(), n)) : 0;
    m_written += written;
    m_dropped += out.size() - written;
}

void AudioOutput::followDefaultOutput()
{
    if (!m_active)
        return;
    const QAudioDevice output = QMediaDevices::defaultAudioOutput();
    const QByteArray id = output.isNull() ? QByteArray() : output.id();
    if (m_sink && m_sink->error() == QAudio::NoError && id == m_deviceId)
        return;   // still playing on the default output
    if (m_sink)
        m_sink->stop();
    m_device = nullptr;
    m_sink.reset();
    if (!output.isNull() && id != m_deviceId)
        emit log(QStringLiteral("audio: the PC's sound output is now \"%1\"").arg(output.description()));
    openSink();
}

void AudioOutput::stop()
{
    m_active = false;
    if (m_sink && m_written > 0) {
        const double perMs = double(m_sampleRate) * m_frameBytes / 1000.0;
        emit log(QStringLiteral("audio: played %1 s, ran dry %2 times, dropped %3 ms")
                     .arg(double(m_written) / perMs / 1000.0, 0, 'f', 1).arg(m_underruns).arg(qRound(double(m_dropped) / perMs)));
    }
    m_written = 0;
    if (m_sink)
        m_sink->stop();
    m_device = nullptr;
    m_sink.reset();
}

void AudioOutput::setMuted(bool muted)
{
    m_muted = muted;
    if (m_sink)
        m_sink->setVolume(muted ? 0.0 : 1.0);
}

} // namespace sp::ui
