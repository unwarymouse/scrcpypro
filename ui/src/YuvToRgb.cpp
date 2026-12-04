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

YuvCoefficients yuvCoefficients(const VideoFrame& f)
{
    const bool bt601 = f.matrix == VideoFrame::ColorMatrix::Bt601;
    if (f.fullRange) {
        if (bt601)
            return {1.0f, 0.0f, 1.402f, 0.3441f, 0.7141f, 1.772f};
        return {1.0f, 0.0f, 1.5748f, 0.1873f, 0.4681f, 1.8556f};
    }
    // Limited range: 255/219 on luma (16/256 offset, as the shader always had), 255/224 on chroma.
    if (bt601)
        return {1.1644f, 0.0625f, 1.5960f, 0.3918f, 0.8130f, 2.0172f};
    return {1.1644f, 0.0625f, 1.7927f, 0.2132f, 0.5329f, 2.1124f};
}

// The same coefficients in 8.8 fixed point (BT.709 limited: 298, 459, 55, 136, 541).
QImage yuv420ToImage(const VideoFrame& f)
{
    if (!isCompleteYuv420(f))
        return {};
    const YuvCoefficients k = yuvCoefficients(f);
    const auto fixed = [](float v) { return int(v * 256.0f + 0.5f); };
    const int ys = fixed(k.yScale), yo = int(k.yOffset * 256.0f + 0.5f);   // 0.0625 -> 16
    const int rv = fixed(k.rv), gu = fixed(k.gu), gv = fixed(k.gv), bu = fixed(k.bu);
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
            const int c = ys * (yRow[col] - yo) + 128;
            const int d = uRow[col / 2] - 128;
            const int e = vRow[col / 2] - 128;
            out[col] = qRgb(clamp8((c + rv * e) >> 8), clamp8((c - gu * d - gv * e) >> 8), clamp8((c + bu * d) >> 8));
        }
    }
    return img;
}

} // namespace sp::ui
