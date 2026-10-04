#pragma once

#include <QPoint>
#include <QRectF>
#include <QSize>
#include <QSizeF>

#include <optional>

namespace sp::ui {

// Widget position -> video-frame pixels through the letterbox (RENDER §3.2). Logical pixels on
// the widget side: QMouseEvent::position() and QWidget::size() are both device-independent.
struct FrameMapper {
    QSize frame;     // presented frame size F
    QSizeF widget;   // widget size, logical pixels

    // Aspect-fit rectangle centred in the widget; empty if either size is empty.
    QRectF videoRect() const;

    // Frame pixel in [0,F) under widgetPos. Outside the video rect: nullopt, or the nearest
    // edge pixel when clampToEdge. Always nullopt when videoRect() is empty.
    std::optional<QPoint> toFrame(QPointF widgetPos, bool clampToEdge) const;
};

} // namespace sp::ui
