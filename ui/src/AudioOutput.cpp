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
{
}

AudioOutput::~AudioOutput()
{
    stop();
}

bool AudioOutput::isPlaying() const
{
    return m_device != nullptr;
}

bool AudioOutput::isMuted() const
{
    return m_muted;
}

qint64 AudioOutput::droppedBytes() const
{
    return m_dropped;
}

void AudioOutput::start(int sampleRate, int channels)
{
    stop();
    m_dropped = 0;
    const auto warn = [this](const QString& why) {
        if (!m_warned)
            emit log(QStringLiteral("audio: %1; the mirror stays silent").arg(why));
        m_warned = true;
    };
    const QAudioDevice output = QMediaDevices::defaultAudioOutput();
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

void AudioOutput::write(const QByteArray& pcm)
{
    if (!m_device)
        return;
    qint64 room = m_sink->bytesFree();
    room -= room % m_frameBytes;
    const qint64 n = std::min<qint64>(room, pcm.size() - pcm.size() % m_frameBytes);
    const qint64 written = n > 0 ? std::max<qint64>(0, m_device->write(pcm.constData(), n)) : 0;
    m_dropped += pcm.size() - written;
}

void AudioOutput::stop()
{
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
