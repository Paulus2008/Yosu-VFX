#include "MaskOverlay.h"

#include "backend/Effects/Catalog/MaskValues.h"
#include "backend/Effects/Stack/EffectChain.h"
#include "backend/Geometry/Transform2D.h"

#include <QLineF>
#include <QPainter>
#include <QPainterPath>
#include <QPolygonF>

#include <algorithm>
#include <cmath>


namespace {

constexpr int SplineSteps = 16; // outline vertices per segment (display only)

// Corner and edge signs in the shape's local axes (u = width, v = height).
constexpr int CornerSigns[4][2] = {{-1, -1}, {1, -1}, {1, 1}, {-1, 1}};
constexpr int EdgeSigns[4][2] = {{0, -1}, {1, 0}, {0, 1}, {-1, 0}};

double dot(const QPointF& a, const QPointF& b) {
    return a.x() * b.x() + a.y() * b.y();
}

double distance(const QPointF& a, const QPointF& b) {
    return QLineF(a, b).length();
}

float clampCentre(double value) {
    return static_cast<float>(std::clamp(value, -0.5, 1.5));
}

} // namespace

// The rectangle / ellipse in picture pixels: centre, local axes, half sizes.
struct MaskOverlay::Frame {
    QPointF centre;
    QPointF u; // width axis
    QPointF v; // height axis
    double hx = 0.0;
    double hy = 0.0;

    QPointF at(double sx, double sy) const { return centre + u * (sx * hx) + v * (sy * hy); }
};

std::optional<MaskOverlay::Kind> MaskOverlay::kindOf(const QString& effectId) {
    if (effectId == QLatin1String("mask.rectangle")) {
        return Kind::Rectangle;
    }
    if (effectId == QLatin1String("mask.ellipse")) {
        return Kind::Ellipse;
    }
    if (effectId == QLatin1String("mask.spline")) {
        return Kind::Spline;
    }
    if (effectId == MaskValues::Gradient) {
        return Kind::Gradient;
    }
    return std::nullopt;
}

std::size_t MaskOverlay::rotationIndex() const {
    return kind_ == Kind::Gradient ? static_cast<std::size_t>(MaskValues::GradientRotation) : static_cast<std::size_t>(Rotation);
}

MaskOverlay::MaskOverlay(Kind kind, std::vector<float> values)
    : kind_(kind), values_(std::move(values)) {
    const std::size_t needed =
        kind_ == Kind::Spline ? SplineFirstPoint + 2 * MaskSplinePoints : Rotation + 1;
    values_.resize(std::max(values_.size(), needed), 0.0F);
}

void MaskOverlay::setValues(std::vector<float> values) {
    const std::size_t size = values_.size();
    values_ = std::move(values);
    values_.resize(std::max(values_.size(), size), 0.0F);
}

void MaskOverlay::setEditHandler(EditHandler handler) {
    editHandler_ = std::move(handler);
}

MaskOverlay::Frame MaskOverlay::shapeFrame(const std::vector<float>& values,
                                           const ViewerMapping& mapping) const {
    const double width = mapping.picture().width();
    const double height = mapping.picture().height();
    const auto [c, s] = Turn2D::ofDegrees(values[rotationIndex()]);
    Frame frame;
    frame.centre = {values[CenterX] * width, values[CenterY] * height};
    // As the MaskShape kernel: local x = cos*dx + sin*dy (pixels, y down).
    frame.u = {c, s};
    frame.v = {-s, c};
    if (kind_ == Kind::Gradient) {
        frame.hx = 0.35 * width; // a line, no box
        return frame;
    }
    frame.hx = std::max(0.0, values[Width] * width * 0.5);
    frame.hy = std::max(0.0, values[Height] * height * 0.5);
    return frame;
}

int MaskOverlay::pointCount() const {
    return std::clamp(static_cast<int>(values_[SplineCount] + 0.5F), 3, MaskSplinePoints);
}

std::vector<QPointF> MaskOverlay::splineOutline(const ViewerMapping& mapping) const {
    // The closed Catmull-Rom curve of the MaskSpline kernel.
    const int count = pointCount();
    const auto point = [&](int index) {
        const int i = (index + count) % count;
        return QPointF(values_[static_cast<std::size_t>(SplineFirstPoint + 2 * i)],
                       values_[static_cast<std::size_t>(SplineFirstPoint + 2 * i + 1)]);
    };
    std::vector<QPointF> outline;
    for (int segment = 0; segment < count; ++segment) {
        const QPointF p0 = point(segment - 1);
        const QPointF p1 = point(segment);
        const QPointF p2 = point(segment + 1);
        const QPointF p3 = point(segment + 2);
        for (int step = 0; step < SplineSteps; ++step) {
            const double t = static_cast<double>(step) / SplineSteps;
            const QPointF value =
                0.5 * (2.0 * p1 + (p2 - p0) * t + (2.0 * p0 - 5.0 * p1 + 4.0 * p2 - p3) * t * t +
                       (3.0 * p1 - p0 - 3.0 * p2 + p3) * t * t * t);
            outline.push_back(mapping.fromNormalized(value));
        }
    }
    return outline;
}

QPointF MaskOverlay::handlePosition(const Hit& hit, const ViewerMapping& mapping) const {
    if (kind_ == Kind::Spline) {
        if (hit.handle != Handle::Point) {
            return {};
        }
        const int i = std::clamp(hit.index, 0, MaskSplinePoints - 1);
        return mapping.fromNormalized(
            {values_[static_cast<std::size_t>(SplineFirstPoint + 2 * i)],
             values_[static_cast<std::size_t>(SplineFirstPoint + 2 * i + 1)]});
    }
    const Frame frame = shapeFrame(values_, mapping);
    const int i = std::clamp(hit.index, 0, 3);
    switch (hit.handle) {
    case Handle::Corner:
        return mapping.toWidget(frame.at(CornerSigns[i][0], CornerSigns[i][1]));
    case Handle::Edge:
        return mapping.toWidget(frame.at(EdgeSigns[i][0], EdgeSigns[i][1]));
    case Handle::Rotation: {
        const QPointF top = mapping.toWidget(frame.at(0, -1));
        // Away from the centre along the height axis, a fixed screen distance.
        QPointF direction = mapping.toWidget(frame.at(0, -1) - frame.v) - top;
        const double length = std::hypot(direction.x(), direction.y());
        direction = length > 0.0 ? direction / length : QPointF(0.0, -1.0);
        return top + direction * RotationDistance;
    }
    case Handle::Body:
        return mapping.toWidget(frame.centre);
    case Handle::None:
    case Handle::Point:
        break;
    }
    return {};
}

MaskOverlay::Hit MaskOverlay::hitTest(const QPointF& point, const ViewerMapping& mapping) const {
    if (!mapping.isValid()) {
        return {};
    }
    const auto near = [&](const Hit& hit) {
        return distance(handlePosition(hit, mapping), point) <= HandleRadius;
    };
    if (kind_ == Kind::Spline) {
        // The topmost (last) point wins when points overlap.
        for (int i = pointCount() - 1; i >= 0; --i) {
            if (near({Handle::Point, i})) {
                return {Handle::Point, i};
            }
        }
        const std::vector<QPointF> outline = splineOutline(mapping);
        if (QPolygonF(QList<QPointF>(outline.begin(), outline.end()))
                .containsPoint(point, Qt::OddEvenFill)) {
            return {Handle::Body, 0};
        }
        return {};
    }
    if (near({Handle::Rotation, 0})) {
        return {Handle::Rotation, 0};
    }
    if (kind_ == Kind::Gradient) {
        const QPointF from = handlePosition({Handle::Edge, 3}, mapping);
        const QPointF to = handlePosition({Handle::Edge, 1}, mapping);
        const QPointF along = to - from;
        const double length = std::hypot(along.x(), along.y());
        const double at = length > 0.0 ? std::clamp(dot(point - from, along) / (length * length), 0.0, 1.0) : 0.0;
        return distance(from + along * at, point) <= HandleRadius ? Hit{Handle::Body, 0} : Hit{};
    }
    for (int i = 0; i < 4; ++i) {
        if (near({Handle::Corner, i})) {
            return {Handle::Corner, i};
        }
    }
    for (int i = 0; i < 4; ++i) {
        if (near({Handle::Edge, i})) {
            return {Handle::Edge, i};
        }
    }
    const Frame frame = shapeFrame(values_, mapping);
    const QPointF local = mapping.toPicture(point) - frame.centre;
    const double lx = dot(local, frame.u);
    const double ly = dot(local, frame.v);
    const bool inside = kind_ == Kind::Ellipse
        ? (frame.hx > 0.0 && frame.hy > 0.0 &&
           (lx * lx) / (frame.hx * frame.hx) + (ly * ly) / (frame.hy * frame.hy) <= 1.0)
        : std::abs(lx) <= frame.hx && std::abs(ly) <= frame.hy;
    return inside ? Hit{Handle::Body, 0} : Hit{};
}

void MaskOverlay::paint(QPainter& painter, const ViewerMapping& mapping) const {
    if (!mapping.isValid()) {
        return;
    }
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing, true);
    QPainterPath outline;
    std::vector<QPointF> handles;
    if (kind_ == Kind::Spline) {
        const std::vector<QPointF> curve = splineOutline(mapping);
        outline.addPolygon(QPolygonF(QList<QPointF>(curve.begin(), curve.end())));
        outline.closeSubpath();
        for (int i = 0; i < pointCount(); ++i) {
            handles.push_back(handlePosition({Handle::Point, i}, mapping));
        }
    } else {
        const Frame frame = shapeFrame(values_, mapping);
        if (kind_ == Kind::Ellipse) {
            constexpr int Steps = 96;
            for (int step = 0; step <= Steps; ++step) {
                const auto [c, s] = Turn2D::ofDegrees(360.0 * step / Steps);
                const QPointF p = mapping.toWidget(frame.at(c, s));
                step == 0 ? outline.moveTo(p) : outline.lineTo(p);
            }
        } else {
            for (int i = 0; i < 4; ++i) {
                const QPointF p = handlePosition({Handle::Corner, i}, mapping);
                i == 0 ? outline.moveTo(p) : outline.lineTo(p);
            }
            outline.closeSubpath();
        }
        for (int i = 0; i < 4 && kind_ != Kind::Gradient; ++i) {
            handles.push_back(handlePosition({Handle::Corner, i}, mapping));
            handles.push_back(handlePosition({Handle::Edge, i}, mapping));
        }
        // Rotation: a stem from the top edge to a round handle.
        const QPointF top = handlePosition({Handle::Edge, 0}, mapping);
        const QPointF rotation = handlePosition({Handle::Rotation, 0}, mapping);
        painter.setPen(QPen(QColor(0, 0, 0, 160), 3.0));
        painter.drawLine(top, rotation);
        painter.setPen(QPen(QColor(255, 255, 255, 230), 1.25));
        painter.drawLine(top, rotation);
        painter.setBrush(QColor(255, 196, 64));
        painter.setPen(QPen(QColor(20, 20, 20), 1.0));
        painter.drawEllipse(rotation, 5.0, 5.0);
        // Centre cross.
        const QPointF centre = mapping.toWidget(frame.centre);
        painter.setPen(QPen(QColor(255, 255, 255, 220), 1.0));
        painter.drawLine(centre - QPointF(5, 0), centre + QPointF(5, 0));
        painter.drawLine(centre - QPointF(0, 5), centre + QPointF(0, 5));
    }
    painter.setBrush(Qt::NoBrush);
    painter.setPen(QPen(QColor(0, 0, 0, 160), 3.0));
    painter.drawPath(outline);
    painter.setPen(QPen(QColor(255, 196, 64), 1.5));
    painter.drawPath(outline);
    painter.setPen(QPen(QColor(20, 20, 20), 1.0));
    painter.setBrush(QColor(255, 255, 255));
    for (const QPointF& handle : handles) {
        painter.drawRect(QRectF(handle - QPointF(4, 4), QSizeF(8, 8)));
    }
    painter.restore();
}

bool MaskOverlay::press(const QPointF& point, const ViewerMapping& mapping,
                        Qt::KeyboardModifiers) {
    grabbed_ = hitTest(point, mapping);
    if (grabbed_.handle == Handle::None) {
        return false;
    }
    pressValues_ = values_;
    pressPoint_ = point;
    return true;
}

void MaskOverlay::move(const QPointF& point, const ViewerMapping& mapping,
                       Qt::KeyboardModifiers modifiers) {
    if (grabbed_.handle == Handle::None || !mapping.isValid()) {
        return;
    }
    const QPointF delta = mapping.toNormalized(point) - mapping.toNormalized(pressPoint_);
    std::vector<Edit> edits;
    if (kind_ == Kind::Spline) {
        const auto movePoint = [&](int i, const QPointF& to) {
            edits.push_back({SplineFirstPoint + 2 * i, clampCentre(to.x())});
            edits.push_back({SplineFirstPoint + 2 * i + 1, clampCentre(to.y())});
        };
        if (grabbed_.handle == Handle::Point) {
            const int i = grabbed_.index;
            movePoint(i, QPointF(pressValues_[static_cast<std::size_t>(SplineFirstPoint + 2 * i)],
                                 pressValues_[static_cast<std::size_t>(SplineFirstPoint + 2 * i + 1)]) +
                             delta);
        } else {
            for (int i = 0; i < pointCount(); ++i) {
                movePoint(i,
                          QPointF(pressValues_[static_cast<std::size_t>(SplineFirstPoint + 2 * i)],
                                  pressValues_[static_cast<std::size_t>(SplineFirstPoint + 2 * i + 1)]) +
                              delta);
            }
        }
        emitEdits(std::move(edits));
        return;
    }

    const double width = mapping.picture().width();
    const double height = mapping.picture().height();
    const Frame frame = shapeFrame(pressValues_, mapping);
    const QPointF pointer = mapping.toPicture(point);
    switch (grabbed_.handle) {
    case Handle::Body:
        edits.push_back({CenterX, clampCentre(pressValues_[CenterX] + delta.x())});
        edits.push_back({CenterY, clampCentre(pressValues_[CenterY] + delta.y())});
        break;
    case Handle::Rotation: {
        const QPointF d = pointer - frame.centre;
        // The handle sits on the -v side: angle(-v) = rotation - 90 degrees.
        double degrees = Turn2D::degreesOf(d.x(), d.y()) + 90.0;
        if (modifiers & Qt::ShiftModifier) {
            degrees = std::round(degrees / 15.0) * 15.0;
        }
        while (degrees > 180.0) degrees -= 360.0;
        while (degrees < -180.0) degrees += 360.0;
        edits.push_back({static_cast<int>(rotationIndex()), static_cast<float>(degrees)});
        break;
    }
    case Handle::Corner:
    case Handle::Edge: {
        const int i = grabbed_.index;
        const int sx = grabbed_.handle == Handle::Corner ? CornerSigns[i][0] : EdgeSigns[i][0];
        const int sy = grabbed_.handle == Handle::Corner ? CornerSigns[i][1] : EdgeSigns[i][1];
        double hx = frame.hx;
        double hy = frame.hy;
        QPointF centre = frame.centre;
        if (modifiers & Qt::AltModifier) {
            // Around the centre.
            const QPointF d = pointer - frame.centre;
            if (sx != 0) hx = std::abs(dot(d, frame.u));
            if (sy != 0) hy = std::abs(dot(d, frame.v));
        } else {
            // The opposite side stays where it is.
            const QPointF anchor = frame.at(-sx, -sy);
            const QPointF d = pointer - anchor;
            if (sx != 0) hx = std::max(0.0, sx * dot(d, frame.u)) / 2.0;
            if (sy != 0) hy = std::max(0.0, sy * dot(d, frame.v)) / 2.0;
            centre = anchor + frame.u * (sx * hx) + frame.v * (sy * hy);
            if (sx == 0) centre += frame.u * dot(frame.centre - anchor, frame.u);
            if (sy == 0) centre += frame.v * dot(frame.centre - anchor, frame.v);
        }
        if (sx != 0) {
            edits.push_back({Width, static_cast<float>(std::clamp(2.0 * hx / width, 0.0, 2.0))});
        }
        if (sy != 0) {
            edits.push_back({Height, static_cast<float>(std::clamp(2.0 * hy / height, 0.0, 2.0))});
        }
        edits.push_back({CenterX, clampCentre(centre.x() / width)});
        edits.push_back({CenterY, clampCentre(centre.y() / height)});
        break;
    }
    case Handle::None:
    case Handle::Point:
        break;
    }
    emitEdits(std::move(edits));
}

void MaskOverlay::release(const QPointF&, const ViewerMapping&) {
    grabbed_ = {};
    pressValues_.clear();
}

Qt::CursorShape MaskOverlay::cursorAt(const QPointF& point, const ViewerMapping& mapping) const {
    const Hit hit = grabbed_.handle != Handle::None ? grabbed_ : hitTest(point, mapping);
    switch (hit.handle) {
    case Handle::Body:
        return Qt::SizeAllCursor;
    case Handle::Point:
        return Qt::PointingHandCursor;
    case Handle::Rotation:
        return Qt::CrossCursor;
    case Handle::Corner:
        return hit.index % 2 == 0 ? Qt::SizeFDiagCursor : Qt::SizeBDiagCursor;
    case Handle::Edge:
        return hit.index % 2 == 0 ? Qt::SizeVerCursor : Qt::SizeHorCursor;
    case Handle::None:
        break;
    }
    return Qt::ArrowCursor;
}

void MaskOverlay::emitEdits(std::vector<Edit> edits) {
    // Only what changed; the values follow at once so the next move and
    // the paint see them even before the owner hands them back.
    edits.erase(std::remove_if(edits.begin(), edits.end(),
                               [this](const Edit& edit) {
                                   return edit.index < 0 ||
                                          edit.index >= static_cast<int>(values_.size()) ||
                                          values_[static_cast<std::size_t>(edit.index)] ==
                                              edit.value;
                               }),
                edits.end());
    if (edits.empty()) {
        return;
    }
    for (const Edit& edit : edits) {
        values_[static_cast<std::size_t>(edit.index)] = edit.value;
    }
    if (editHandler_) {
        editHandler_(edits);
    }
}
