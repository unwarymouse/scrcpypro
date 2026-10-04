#pragma once

#include "sp/VideoFrame.h"

#include <QMutex>

#include <optional>

namespace sp {

// Single-slot hand-off from the decode thread to the GUI (scrcpy's frame_buffer, RENDER §4.3):
// the GUI always gets the newest frame, at most one wake-up is in flight, bursts never queue up.
class FrameMailbox {
public:
    // Decode thread. Returns true if the GUI must be woken (no frame was pending); false if a
    // pending, not-yet-taken frame was overwritten (the wake-up already posted will pick this one up).
    bool push(VideoFrame f);

    // GUI thread. The pending frame, or nullopt if there is none.
    std::optional<VideoFrame> take();

    // Frames overwritten before being taken (stats).
    int skipped() const;

private:
    mutable QMutex m_mutex;
    VideoFrame m_pending;
    bool m_hasPending = false;
    int m_skipped = 0;
};

} // namespace sp
