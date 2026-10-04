#include "sp/ui/YuvToRgb.h"

#include <algorithm>

namespace sp::ui {

namespace {

bool planeComplete(const QByteArray& plane, int stride, int cols, int rows)
{
    return stride >= cols && qint64(plane.size()) >= qint64(stride) * (rows - 1) + cols;
}

inline int clamp8(int v)
{
    return std::clamp(v, 0, 255);
}

} // namespace

bool isCompleteYuv420(const VideoFrame& f)
{
    if (!f.isValid())
        return false;
    const int cw = (f.width + 1) / 2, ch = (f.height + 1) / 2;
    return planeComplete(f.planes[0], f.strides[0], f.width, f.height)
        && planeComplete(f.planes[1], f.strides[1], cw, ch)
        && planeComplete(f.planes[2], f.strides[2], cw, ch);
}

// BT.709 limited range in 8.8 fixed point: 1.1644*256 = 298, 1.7927*256 = 459,
// 0.2132*256 = 55, 0.5329*256 = 136, 2.1124*256 = 541.
QImage yuv420ToImage(const VideoFrame& f)
{
    if (!isCompleteYuv420(f))
        return {};
    QImage img(f.width, f.height, QImage::Format_RGB32);
    const auto* yp = reinterpret_cast<const uchar*>(f.planes[0].constData());
    const auto* up = reinterpret_cast<const uchar*>(f.planes[1].constData());
    const auto* vp = reinterpret_cast<const uchar*>(f.planes[2].constData());
    for (int row = 0; row < f.height; ++row) {
        auto* out = reinterpret_cast<QRgb*>(img.scanLine(row));
        const uchar* yRow = yp + qsizetype(row) * f.strides[0];
        const uchar* uRow = up + qsizetype(row / 2) * f.strides[1];
        const uchar* vRow = vp + qsizetype(row / 2) * f.strides[2];
        for (int col = 0; col < f.width; ++col) {
            const int c = 298 * (yRow[col] - 16) + 128;
            const int d = uRow[col / 2] - 128;
            const int e = vRow[col / 2] - 128;
            out[col] = qRgb(clamp8((c + 459 * e) >> 8), clamp8((c - 55 * d - 136 * e) >> 8), clamp8((c + 541 * d) >> 8));
        }
    }
    return img;
}

} // namespace sp::ui
