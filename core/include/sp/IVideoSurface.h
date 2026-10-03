#pragma once

#include "sp/VideoFrame.h"

#include <QRect>
#include <QSize>

namespace sp {

// Where decoded frames are shown. Implemented by the UI (VideoView) and by test doubles.
class IVideoSurface {
public:
    virtual ~IVideoSurface() = default;
    virtual void present(const VideoFrame& frame) = 0;   // GUI thread only
    virtual QSize presentedFrameSize() const = 0;        // size of the last presented frame, (0,0) if none
    virtual QRect displayedVideoRect() const = 0;        // letterbox rect in widget logical pixels
};

} // namespace sp
