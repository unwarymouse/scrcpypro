#include "sp/audio/AudioResampler.h"

#include <cmath>

namespace sp {

QByteArray AudioResampler::process(const QByteArray& pcm, double ratio)
{
    const auto* in = reinterpret_cast<const qint16*>(pcm.constData());
    const qsizetype n = pcm.size() / 4;
    if (n == 0)
        return {};
    QByteArray result(qsizetype(double(n) / ratio + 4.0) * 4, Qt::Uninitialized);
    auto* out = reinterpret_cast<qint16*>(result.data());
    qsizetype produced = 0;
    const qsizetype room = result.size() / 4;
    // An output frame lies between input frames i and i + 1; frame -1 is the previous chunk's last.
    while (m_pos < double(n - 1) && produced < room) {
        const double base = std::floor(m_pos);
        const qsizetype i = qsizetype(base);
        const double t = m_pos - base;
        for (int channel = 0; channel < 2; ++channel) {
            const double a = i < 0 ? m_last[channel] : in[i * 2 + channel];
            const double b = in[(i + 1) * 2 + channel];
            *out++ = qint16(std::lrint(a + (b - a) * t));
        }
        ++produced;
        m_pos += ratio;
    }
    m_pos -= double(n);
    m_last[0] = in[(n - 1) * 2];
    m_last[1] = in[(n - 1) * 2 + 1];
    result.truncate(produced * 4);
    return result;
}

void AudioResampler::reset()
{
    m_pos = 0;
    m_last[0] = m_last[1] = 0;
}

} // namespace sp
