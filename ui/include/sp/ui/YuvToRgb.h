#pragma once

#include "sp/VideoFrame.h"

#include <QImage>

namespace sp::ui {

// True when the frame is valid and every plane holds its full rows at its stride
// (Y w x h, U/V (w+1)/2 x (h+1)/2).
bool isCompleteYuv420(const VideoFrame& frame);

// YUV420P (BT.709 limited range) -> RGB32 with integer arithmetic. Used by VideoView's QPainter
// fallback when OpenGL is unavailable. Null image for an incomplete frame.
QImage yuv420ToImage(const VideoFrame& frame);

} // namespace sp::ui
