#pragma once

#include <QByteArray>
#include <QSize>

#include <array>

namespace sp {

// One decoded picture in YUV420P, owned by value (implicitly shared planes).
struct VideoFrame {
    int width = 0, height = 0;
    std::array<QByteArray, 3> planes;   // Y, U, V (YUV420P); U/V are (width+1)/2 x (height+1)/2
    std::array<int, 3> strides{};       // bytes per row of each plane in `planes`
    qint64 ptsUs = 0;

    bool isValid() const { return width > 0 && height > 0 && !planes[0].isEmpty(); }
    QSize size() const { return {width, height}; }
};

} // namespace sp
