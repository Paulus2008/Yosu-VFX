#include "CornersOverlay.h"

#include <QLineF>
#include <QPainter>
#include <QPolygonF>

int CornersOverlay::hitTest(const QPointF& point, const ViewerMapping& mapping) const {
    if (!mapping.isValid()) {
        return None;
    }
    int nearest = None;
    double distance = HandleRadius;
    QPolygonF quad;
    for (int corner = 0; corner < 4; ++corner) {
        quad << cornerPosition(corner, mapping);
        const double d = QLineF(quad.back(), point).length();
        if (d <= distance) {
            distance = d;
            nearest = corner;
        }
    }
    return nearest != None ? nearest : quad.containsPoint(point, Qt::OddEvenFill) ? Body : None;
}

QPointF CornersOverlay::cornerPosition(int corner, const ViewerMapping& mapping) const {
    const auto at = static_cast<std::size_t>(corner) * 2;
    return mapping.fromNormalized({static_cast<double>(corners_[at]), static_cast<double>(corners_[at + 1])});
}

void CornersOverlay::paint(QPainter& painter, const ViewerMapping& mapping) const {
    if (!mapping.isValid()) {
        return;
    }
    QPolygonF quad;
    for (int corner = 0; corner < 4; ++corner) {
        quad << cornerPosition(corner, mapping);
    }
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setBrush(Qt::NoBrush);
    painter.setPen(QPen(QColor(0, 0, 0, 160), 3.5));
    painter.drawPolygon(quad);
    painter.setPen(QPen(QColor(255, 196, 64), 1.75, certain_ ? Qt::SolidLine : Qt::DashLine));
    painter.drawPolygon(quad);
    for (int corner = 0; corner < 4; ++corner) {
        const QPointF at = quad[corner];
        // The first corner is filled: it says how the surface is turned.
        painter.setPen(QPen(QColor(20, 20, 20), 1.0));
        painter.setBrush(corner == 0 ? QColor(255, 196, 64) : QColor(255, 255, 255));
        painter.drawEllipse(at, HandleRadius * 0.6, HandleRadius * 0.6);
        painter.drawPoint(at);
    }
    painter.restore();
}

bool CornersOverlay::press(const QPointF& point, const ViewerMapping& mapping, Qt::KeyboardModifiers) {
    grabbed_ = hitTest(point, mapping);
    pressCorners_ = corners_;
    pressPoint_ = point;
    return grabbed_ != None;
}

void CornersOverlay::move(const QPointF& point, const ViewerMapping& mapping, Qt::KeyboardModifiers) {
    if (grabbed_ == None || !mapping.isValid()) {
        return;
    }
    const QPointF delta = mapping.toNormalized(point) - mapping.toNormalized(pressPoint_);
    Corners next = pressCorners_;
    for (std::size_t corner = 0; corner < 4; ++corner) {
        if (grabbed_ == Body || grabbed_ == static_cast<int>(corner)) {
            next[corner * 2] += static_cast<float>(delta.x());
            next[corner * 2 + 1] += static_cast<float>(delta.y());
        }
    }
    if (next == corners_) {
        return;
    }
    corners_ = next;
    if (editHandler_) {
        editHandler_(next);
    }
}

void CornersOverlay::release(const QPointF&, const ViewerMapping&) {
    grabbed_ = None;
}

Qt::CursorShape CornersOverlay::cursorAt(const QPointF& point, const ViewerMapping& mapping) const {
    const int hit = hitTest(point, mapping);
    return hit == None ? Qt::ArrowCursor : hit == Body ? Qt::SizeAllCursor : Qt::PointingHandCursor;
}
