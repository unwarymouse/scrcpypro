#pragma once

#include "sp/VideoFrame.h"

#include <QImage>

namespace sp::ui {

// True when the frame is valid and every plane holds its full rows at its stride
// (Y w x h, U/V (w+1)/2 x (h+1)/2).
bool isCompleteYuv420(const VideoFrame& frame);

// Y'CbCr -> RGB for a frame's matrix and range, with Y, Cb, Cr normalised to 0..1:
//   y = yScale * (Y - yOffset); u = Cb - 0.5; v = Cr - 0.5
//   R = y + rv * v; G = y - gu * u - gv * v; B = y + bu * u
// (limited range folds 255/224 into the chroma factors). The GL shader gets these as uniforms.
struct YuvCoefficients {
    float yScale, yOffset, rv, gu, gv, bu;
};
YuvCoefficients yuvCoefficients(const VideoFrame& frame);

// YUV420P -> RGB32 with integer arithmetic, honouring the frame's matrix and range. Used by
// VideoView's QPainter fallback when OpenGL is unavailable. Null image for an incomplete frame.
QImage yuv420ToImage(const VideoFrame& frame);

} // namespace sp::ui
