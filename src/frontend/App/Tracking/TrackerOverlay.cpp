#include "TrackerOverlay.h"

#include "backend/Geometry/Transform2D.h"
#include "backend/Tracking/Model/TrackerParameters.h"

#include <QPainter>
#include <QPainterPath>
#include <QPen>

#include <cmath>

TrackerOverlay::TrackerOverlay(std::vector<float> values)
    : region_(MaskOverlay::Kind::Rectangle, std::move(values)) {}

void TrackerOverlay::setTrackedFrame(std::optional<MotionMatrix> motion, float confidence) {
    motion_ = std::move(motion);
    confidence_ = confidence;
}

void TrackerOverlay::setVectors(std::vector<PreviewVector> vectors) {
    vectors_ = std::move(vectors);
}

std::vector<QPointF> TrackerOverlay::trackedCorners(const QSize& picture) const {
    if (!motion_ || picture.isEmpty()) {
        return {};
    }
    const std::vector<float>& values = region_.values();
    if (values.size() <= static_cast<std::size_t>(TrackerValues::RegionRotation)) {
        return {};
    }
    const double w = picture.width();
    const double h = picture.height();
    // The rectangle mask's geometry: centre and size relative to the
    // picture, rotation in picture pixels.
    Transform2D place;
    place.positionX = (values[TrackerValues::RegionX] - 0.5) * w;
    place.positionY = (values[TrackerValues::RegionY] - 0.5) * h;
    place.rotation = values[TrackerValues::RegionRotation];
    const Matrix2D region = place.toPixelMatrix();
    const double hx = 0.5 * values[TrackerValues::RegionWidth] * w;
    const double hy = 0.5 * values[TrackerValues::RegionHeight] * h;
    static constexpr int Signs[4][2] = {{-1, -1}, {1, -1}, {1, 1}, {-1, 1}};
    std::vector<QPointF> corners;
    for (const auto& sign : Signs) {
        const auto [x, y] = region.map(sign[0] * hx, sign[1] * hy);
        const auto mapped = motion_->map(x / h, y / h);
        if (!mapped) {
            return {};
        }
        corners.emplace_back(mapped->first * h + 0.5 * w, mapped->second * h + 0.5 * h);
    }
    return corners;
}

void TrackerOverlay::paint(QPainter& painter, const ViewerMapping& mapping) const {
    if (!mapping.isValid()) {
        return;
    }
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing, true);
    const double w = mapping.picture().width();
    const double h = mapping.picture().height();
    auto toWidget = [&](double u, double v) {
        return mapping.toWidget(QPointF(u * h + 0.5 * w, v * h + 0.5 * h));
    };
    // Vector field.
    for (const PreviewVector& vector : vectors_) {
        const QPointF from = toWidget(vector.x0, vector.y0);
        const QPointF to = toWidget(vector.x0 + (vector.x1 - vector.x0) * VectorScale,
                                    vector.y0 + (vector.y1 - vector.y0) * VectorScale);
        painter.setPen(QPen(vector.inlier ? QColor(110, 214, 160, 200) : QColor(235, 80, 80, 200),
                            1.2));
        painter.drawLine(from, to);
        painter.drawEllipse(from, 1.2, 1.2);
    }
    // Tracked frame.
    const std::vector<QPointF> corners = trackedCorners(mapping.picture());
    if (corners.size() == 4) {
        QPolygonF quad;
        for (const QPointF& corner : corners) {
            quad << mapping.toWidget(corner);
        }
        quad << quad.front();
        QPen pen(QColor(196, 140, 236), 2.0);
        if (confidence_ < 0.3F) {
            pen.setStyle(Qt::DashLine);
        }
        painter.setPen(pen);
        painter.setBrush(Qt::NoBrush);
        painter.drawPolyline(quad);
        // Diagonals: shows perspective and rotation at a glance.
        pen.setWidthF(1.0);
        painter.setPen(pen);
        painter.drawLine(quad[0], quad[2]);
        painter.drawLine(quad[1], quad[3]);
    }
    painter.restore();
    region_.paint(painter, mapping);
}

bool TrackerOverlay::press(const QPointF& point, const ViewerMapping& mapping,
                           Qt::KeyboardModifiers modifiers) {
    return region_.press(point, mapping, modifiers);
}

void TrackerOverlay::move(const QPointF& point, const ViewerMapping& mapping,
                          Qt::KeyboardModifiers modifiers) {
    region_.move(point, mapping, modifiers);
}

void TrackerOverlay::release(const QPointF& point, const ViewerMapping& mapping) {
    region_.release(point, mapping);
}

Qt::CursorShape TrackerOverlay::cursorAt(const QPointF& point, const ViewerMapping& mapping) const {
    return region_.cursorAt(point, mapping);
}
