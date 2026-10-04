#include "sp/video/FrameMailbox.h"

#include <utility>

namespace sp {

bool FrameMailbox::push(VideoFrame f)
{
    QMutexLocker lock(&m_mutex);
    const bool previousSkipped = m_hasPending;
    m_pending = std::move(f);
    m_hasPending = true;
    if (previousSkipped)
        ++m_skipped;
    return !previousSkipped;
}

std::optional<VideoFrame> FrameMailbox::take()
{
    QMutexLocker lock(&m_mutex);
    if (!m_hasPending)
        return std::nullopt;
    m_hasPending = false;
    return std::exchange(m_pending, VideoFrame{});
}

int FrameMailbox::skipped() const
{
    QMutexLocker lock(&m_mutex);
    return m_skipped;
}

} // namespace sp
