#include "PickOverlay.h"

#include <QPainter>

void PickOverlay::paint(QPainter& painter, const ViewerMapping& mapping) const {
    if (!at_ || !mapping.isValid()) {
        return;
    }
    const QPointF centre = mapping.fromNormalized(*at_);
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setBrush(Qt::NoBrush);
    for (const auto& [colour, width] : {std::pair(QColor(0, 0, 0, 170), 3.0), std::pair(QColor(255, 196, 64), 1.25)}) {
        painter.setPen(QPen(colour, width));
        painter.drawRect(QRectF(centre - QPointF(9, 9), QSizeF(18, 18)));
        painter.drawLine(centre - QPointF(14, 0), centre - QPointF(4, 0));
        painter.drawLine(centre + QPointF(4, 0), centre + QPointF(14, 0));
        painter.drawLine(centre - QPointF(0, 14), centre - QPointF(0, 4));
        painter.drawLine(centre + QPointF(0, 4), centre + QPointF(0, 14));
    }
    painter.restore();
}

bool PickOverlay::press(const QPointF& point, const ViewerMapping& mapping, Qt::KeyboardModifiers modifiers) {
    const QPointF at = mapping.toNormalized(point);
    if (at.x() < 0.0 || at.y() < 0.0 || at.x() >= 1.0 || at.y() >= 1.0) {
        return false;
    }
    at_ = at;
    clicked_(at, modifiers);
    return true;
}

bool PickOverlay::hover(const QPointF& point, const ViewerMapping& mapping) {
    at_ = mapping.toNormalized(point);
    return true;
}
