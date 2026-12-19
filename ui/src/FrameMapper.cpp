#include "sp/ui/FrameMapper.h"

#include <algorithm>
#include <cmath>

namespace sp::ui {

// Products are formed before divisions so that common exact cases (e.g. the widget centre)
// map to exact integers instead of landing a hair below them.
QRectF FrameMapper::videoRect() const
{
    if (frame.isEmpty() || widget.isEmpty())
        return {};
    const double fw = frame.width(), fh = frame.height();
    const double ww = widget.width(), wh = widget.height();
    if (ww * fh > wh * fw) {   // widget is wider than the video: bars left and right
        const double vw = fw * wh / fh;
        const double x = align & Qt::AlignLeft ? 0 : align & Qt::AlignRight ? ww - vw : (ww - vw) / 2;
        return {x, 0, vw, wh};
    }
    const double vh = fh * ww / fw;   // bars above and below (or none)
    return {0, (wh - vh) / 2, ww, vh};
}

std::optional<QPoint> FrameMapper::toFrame(QPointF widgetPos, bool clampToEdge) const
{
    const QRectF r = videoRect();
    if (r.isEmpty())
        return std::nullopt;
    const double fw = frame.width(), fh = frame.height();
    double x = (widgetPos.x() - r.x()) * fw / r.width();
    double y = (widgetPos.y() - r.y()) * fh / r.height();
    const bool inside = x >= 0 && y >= 0 && x < fw && y < fh;
    if (!inside && !clampToEdge)
        return std::nullopt;
    x = std::clamp(std::floor(x), 0.0, fw - 1);
    y = std::clamp(std::floor(y), 0.0, fh - 1);
    return QPoint(int(x), int(y));
}

} // namespace sp::ui
