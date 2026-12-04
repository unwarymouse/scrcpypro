#pragma once

#include <QByteArray>
#include <QSize>

#include <array>

namespace sp {

// One decoded picture in YUV420P, owned by value (implicitly shared planes).
struct VideoFrame {
    enum class ColorMatrix : quint8 { Bt709, Bt601 };

    int width = 0, height = 0;
    std::array<QByteArray, 3> planes;   // Y, U, V (YUV420P); U/V are (width+1)/2 x (height+1)/2
    std::array<int, 3> strides{};       // bytes per row of each plane in `planes`
    qint64 ptsUs = 0;
    // How Y'CbCr maps to RGB (Decoder::frameColor): the matrix from AVFrame::colorspace (BT.470BG /
    // SMPTE 170M -> BT.601, anything else BT.709), and full range (0-255, AVCOL_RANGE_JPEG / YUVJ)
    // instead of limited (16-235). The defaults are what an unspecified stream gets.
    ColorMatrix matrix = ColorMatrix::Bt709;
    bool fullRange = false;

    bool isValid() const { return width > 0 && height > 0 && !planes[0].isEmpty(); }
    QSize size() const { return {width, height}; }
};

} // namespace sp
