#pragma once

#include <QByteArray>
#include <QtGlobal>

namespace sp {

// Plays 16-bit stereo sound slightly faster or slower (linear interpolation between neighbouring
// frames), so an output can follow a source whose clock runs a little off its own. The position
// carries over from one chunk to the next: there is no seam between chunks. At ratio 1 the frames
// come out unchanged, one frame late.
class AudioResampler {
public:
    // `pcm`: whole frames (4 bytes each). `ratio`: input frames used per output frame, so 1.005
    // gives 0.5 % fewer frames (faster) and 0.995 gives 0.5 % more (slower).
    QByteArray process(const QByteArray& pcm, double ratio);
    void reset();

private:
    double m_pos = 0;             // the next output frame, in input frames from the next chunk's start (>= -1)
    qint16 m_last[2] = {0, 0};    // the previous chunk's last frame (position -1)
};

} // namespace sp
