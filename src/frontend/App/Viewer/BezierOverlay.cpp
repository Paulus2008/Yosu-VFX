#include "BezierOverlay.h"

#include <QLineF>
#include <QPainter>
#include <QPainterPath>
#include <QPolygonF>

#include <algorithm>
#include <cmath>

namespace {

constexpr int SegmentSteps = 24; // curve search (display only)
constexpr double MinimumHandle = 1.0; // px; shorter handles lie on their point

float bounded(double value) {
    return static_cast<float>(std::clamp(value, -2.0, 3.0));
}

} // namespace

void BezierOverlay::setPath(BezierPath path) {
    path_ = std::move(path);
    select(shape_, point_);
}

void BezierOverlay::select(int shape, int point) {
    shape_ = path_.shapes.empty() ? 0 : std::clamp(shape, 0, static_cast<int>(path_.shapes.size()) - 1);
    const int points =
        path_.shapes.empty() ? 0 : static_cast<int>(path_.shapes[static_cast<std::size_t>(shape_)].points.size());
    point_ = std::clamp(point, 0, std::max(0, points - 1));
}

std::vector<QPointF> BezierOverlay::outline(int shape, const ViewerMapping& mapping) const {
    std::vector<QPointF> points;
    for (const BezierPath::Vertex& v : path_.flatten(static_cast<std::size_t>(shape), mapping.picture(), 0.25F)) {
        points.push_back(mapping.fromNormalized({v[0], v[1]}));
    }
    return points;
}

QPointF BezierOverlay::outward(int shape, int point, const ViewerMapping& mapping) const {
    const std::vector<BezierPoint>& points = path_.shapes[static_cast<std::size_t>(shape)].points;
    const auto count = static_cast<int>(points.size());
    const auto at = [&](int i) { return mapping.fromNormalized({points[static_cast<std::size_t>(i)].x, points[static_cast<std::size_t>(i)].y}); };
    // Along the curve at the point, by its handles, else by its neighbours.
    QPointF along = handlePosition({Handle::Out, shape, point}, mapping) - handlePosition({Handle::In, shape, point}, mapping);
    if (std::hypot(along.x(), along.y()) < MinimumHandle) {
        along = at((point + 1) % count) - at((point + count - 1) % count);
    }
    double area = 0.0;
    for (int i = 0; i < count; ++i) {
        const QPointF a = at(i);
        const QPointF b = at((i + 1) % count);
        area += a.x() * b.y() - a.y() * b.x();
    }
    const double length = std::hypot(along.x(), along.y());
    if (length < 1e-6) {
        return {0.0, -1.0};
    }
    return QPointF(along.y(), -along.x()) / (area < 0.0 ? -length : length);
}

QPointF BezierOverlay::handlePosition(const Hit& hit, const ViewerMapping& mapping) const {
    if (hit.shape < 0 || hit.shape >= static_cast<int>(path_.shapes.size())) {
        return {};
    }
    const BezierShape& shape = path_.shapes[static_cast<std::size_t>(hit.shape)];
    if (hit.handle == Handle::Curve) {
        const BezierPath::Vertex v = path_.pointAt(static_cast<std::size_t>(hit.shape), hit.point, hit.t);
        return mapping.fromNormalized({v[0], v[1]});
    }
    if (hit.point < 0 || hit.point >= static_cast<int>(shape.points.size())) {
        return {};
    }
    const BezierPoint& p = shape.points[static_cast<std::size_t>(hit.point)];
    switch (hit.handle) {
    case Handle::In: return mapping.fromNormalized({p.x + p.inX, p.y + p.inY});
    case Handle::Out: return mapping.fromNormalized({p.x + p.outX, p.y + p.outY});
    case Handle::Feather:
        return mapping.fromNormalized({p.x, p.y}) +
               outward(hit.shape, hit.point, mapping) *
                   (FeatherReach + static_cast<double>(p.feather) * (mapping.fromNormalized({0, 1}) - mapping.fromNormalized({0, 0})).y());
    default: return mapping.fromNormalized({p.x, p.y});
    }
}

BezierOverlay::Hit BezierOverlay::hitTest(const QPointF& point, const ViewerMapping& mapping) const {
    if (!mapping.isValid() || path_.shapes.empty()) {
        return {};
    }
    const auto near = [&](const Hit& hit) {
        return QLineF(handlePosition(hit, mapping), point).length() <= HandleRadius;
    };
    const auto points = [&](int shape) {
        return static_cast<int>(path_.shapes[static_cast<std::size_t>(shape)].points.size());
    };
    // Points of the selected shape, then its handles, then its curve; then
    // the other shapes (points and curves).
    for (int i = points(shape_) - 1; i >= 0; --i) {
        for (const Handle handle : {Handle::Point, Handle::In, Handle::Out}) {
            if (near({handle, shape_, i})) {
                return {handle, shape_, i};
            }
        }
    }
    if (const Hit feather{Handle::Feather, shape_, point_}; near(feather)) {
        return feather; // of the selected point only
    }
    std::vector<int> order{shape_};
    for (int s = static_cast<int>(path_.shapes.size()) - 1; s >= 0; --s) {
        if (s != shape_) {
            order.push_back(s);
        }
    }
    for (const int s : order) {
        Hit best;
        double distance = HandleRadius;
        for (int segment = 0; segment < path_.shapes[static_cast<std::size_t>(s)].segmentCount(); ++segment) {
            for (int step = 0; step <= SegmentSteps; ++step) {
                const Hit candidate{Handle::Curve, s, segment, static_cast<float>(step) / SegmentSteps};
                const QPointF from = handlePosition(candidate, mapping);
                // The nearest position on the chord to the next step.
                Hit next = candidate;
                next.t = std::min(1.0F, candidate.t + 1.0F / SegmentSteps);
                const QPointF chord = handlePosition(next, mapping) - from;
                const double length2 = QPointF::dotProduct(chord, chord);
                const double u =
                    length2 > 0.0 ? std::clamp(QPointF::dotProduct(point - from, chord) / length2, 0.0, 1.0) : 0.0;
                const double d = QLineF(from + chord * u, point).length();
                if (d < distance) {
                    distance = d;
                    best = candidate;
                    best.t += static_cast<float>(u) * (next.t - candidate.t);
                }
            }
        }
        if (best.handle != Handle::None) {
            return best;
        }
    }
    for (const int s : order) {
        if (!path_.shapes[static_cast<std::size_t>(s)].closed) {
            continue;
        }
        const std::vector<QPointF> curve = outline(s, mapping);
        if (QPolygonF(QList<QPointF>(curve.begin(), curve.end())).containsPoint(point, Qt::OddEvenFill)) {
            return {Handle::Body, s, 0};
        }
    }
    return {};
}

void BezierOverlay::paint(QPainter& painter, const ViewerMapping& mapping) const {
    if (!mapping.isValid()) {
        return;
    }
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing, true);
    for (int s = 0; s < static_cast<int>(path_.shapes.size()); ++s) {
        const std::vector<QPointF> curve = outline(s, mapping);
        if (curve.empty()) {
            continue;
        }
        QPainterPath path(curve.front());
        for (std::size_t i = 1; i < curve.size(); ++i) {
            path.lineTo(curve[i]);
        }
        const ShapeCombine combine = path_.shapes[static_cast<std::size_t>(s)].combine;
        const QColor colour = combine == ShapeCombine::Subtract  ? QColor(255, 110, 100)
                              : combine == ShapeCombine::Intersect ? QColor(110, 190, 255)
                                                                   : QColor(255, 196, 64);
        painter.setPen(QPen(QColor(0, 0, 0, 160), 3.0));
        painter.drawPath(path);
        painter.setPen(QPen(colour, s == shape_ ? 1.75 : 1.0, s == shape_ ? Qt::SolidLine : Qt::DashLine));
        painter.drawPath(path);
    }
    if (shape_ < static_cast<int>(path_.shapes.size())) {
        const BezierShape& shape = path_.shapes[static_cast<std::size_t>(shape_)];
        for (int i = 0; i < static_cast<int>(shape.points.size()); ++i) {
            const QPointF centre = handlePosition({Handle::Point, shape_, i}, mapping);
            if (i == point_ || shape.points[static_cast<std::size_t>(i)].feather > 0.0F) {
                const QPointF end = handlePosition({Handle::Feather, shape_, i}, mapping);
                painter.setPen(QPen(QColor(110, 190, 255), 1.0, Qt::DotLine));
                painter.drawLine(centre, end);
                painter.setPen(QPen(QColor(110, 190, 255), 1.5));
                painter.setBrush(i == point_ ? QBrush(QColor(20, 20, 20)) : QBrush(Qt::NoBrush));
                painter.drawEllipse(end, 3.5, 3.5);
            }
            for (const Handle handle : {Handle::In, Handle::Out}) {
                const QPointF end = handlePosition({handle, shape_, i}, mapping);
                if (QLineF(centre, end).length() < MinimumHandle) {
                    continue;
                }
                painter.setPen(QPen(QColor(230, 230, 230, 200), 1.0));
                painter.drawLine(centre, end);
                painter.setBrush(QColor(110, 214, 160));
                painter.setPen(QPen(QColor(20, 20, 20), 1.0));
                painter.drawEllipse(end, 3.5, 3.5);
            }
            painter.setPen(QPen(QColor(20, 20, 20), 1.0));
            painter.setBrush(i == point_ ? QColor(255, 196, 64) : QColor(255, 255, 255));
            painter.drawRect(QRectF(centre - QPointF(4, 4), QSizeF(8, 8)));
        }
    }
    painter.restore();
}

bool BezierOverlay::press(const QPointF& point, const ViewerMapping& mapping,
                          Qt::KeyboardModifiers modifiers) {
    grabbed_ = {};
    if (!mapping.isValid() || path_.shapes.empty()) {
        return false;
    }
    Hit hit = hitTest(point, mapping);
    if ((modifiers & Qt::ShiftModifier) && hit.handle != Handle::Point) {
        BezierShape& shape = path_.shapes[static_cast<std::size_t>(shape_)];
        if (shape.closed) {
            return false;
        }
        const QPointF at = mapping.toNormalized(point);
        BezierPoint added;
        added.x = bounded(at.x());
        added.y = bounded(at.y());
        BezierPath next = path_;
        next.shapes[static_cast<std::size_t>(shape_)].points.push_back(added);
        hit = {Handle::Point, shape_, static_cast<int>(shape.points.size())};
        point_ = hit.point;
        report(std::move(next), {ShapeEdit::Kind::Append, shape_, 0, 0.0F, {added}});
    } else if ((modifiers & Qt::ControlModifier) && hit.handle == Handle::Point) {
        BezierPath next = path_;
        if (next.shapes.size() > 1 || next.shapes.front().points.size() > 2) {
            next.removePoint(static_cast<std::size_t>(hit.shape), static_cast<std::size_t>(hit.point));
            report(std::move(next), {ShapeEdit::Kind::Remove, hit.shape, hit.point, 0.0F, {}});
        }
        return true; // handled, nothing to drag
    } else if ((modifiers & Qt::ControlModifier) && hit.handle == Handle::Curve) {
        BezierPath next = path_;
        const int inserted = next.insertPoint(static_cast<std::size_t>(hit.shape), hit.point, hit.t);
        if (inserted < 0) {
            return true;
        }
        const ShapeEdit edit{ShapeEdit::Kind::Insert, hit.shape, hit.point, hit.t, {}};
        hit = {Handle::Point, hit.shape, inserted};
        shape_ = hit.shape;
        point_ = inserted;
        report(std::move(next), edit);
    }
    if (hit.handle == Handle::None) {
        return false;
    }
    const bool onPoint = hit.handle != Handle::Curve && hit.handle != Handle::Body;
    if (hit.handle == Handle::Curve) {
        hit.handle = Handle::Body; // the curve moves its shape
    }
    select(hit.shape, onPoint ? hit.point : hit.shape == shape_ ? point_ : 0);
    if (selectionHandler_) {
        selectionHandler_(shape_, point_);
    }
    grabbed_ = hit;
    pressPath_ = path_;
    pressPoint_ = point;
    return true;
}

void BezierOverlay::move(const QPointF& point, const ViewerMapping& mapping, Qt::KeyboardModifiers modifiers) {
    if (grabbed_.handle == Handle::None || !mapping.isValid() ||
        grabbed_.shape >= static_cast<int>(pressPath_.shapes.size())) {
        return;
    }
    const QPointF delta = mapping.toNormalized(point) - mapping.toNormalized(pressPoint_);
    BezierPath next = pressPath_;
    BezierShape& shape = next.shapes[static_cast<std::size_t>(grabbed_.shape)];
    const auto shift = [&delta](BezierPoint& p) {
        p.x = bounded(p.x + delta.x());
        p.y = bounded(p.y + delta.y());
    };
    if (grabbed_.handle == Handle::Body) {
        std::for_each(shape.points.begin(), shape.points.end(), shift);
    } else {
        BezierPoint& p = shape.points[static_cast<std::size_t>(grabbed_.point)];
        if (grabbed_.handle == Handle::Point) {
            shift(p);
        } else if (grabbed_.handle == Handle::Feather) {
            const QPointF way = point - mapping.fromNormalized({p.x, p.y});
            const double height = (mapping.fromNormalized({0, 1}) - mapping.fromNormalized({0, 0})).y();
            p.feather = static_cast<float>(std::clamp(
                (QPointF::dotProduct(way, outward(grabbed_.shape, grabbed_.point, mapping)) - FeatherReach) / height, 0.0, 1.0));
        } else {
            const bool out = grabbed_.handle == Handle::Out;
            p.broken = p.broken || (modifiers & Qt::AltModifier);
            next.setHandle(static_cast<std::size_t>(grabbed_.shape), static_cast<std::size_t>(grabbed_.point), out,
                           static_cast<float>((out ? p.outX : p.inX) + delta.x()),
                           static_cast<float>((out ? p.outY : p.inY) + delta.y()), mapping.picture());
        }
    }
    ShapeEdit edit{ShapeEdit::Kind::Move, grabbed_.shape, 0, 0.0F, shape.points};
    report(std::move(next), std::move(edit));
}

void BezierOverlay::release(const QPointF&, const ViewerMapping&) {
    grabbed_ = {};
}

Qt::CursorShape BezierOverlay::cursorAt(const QPointF& point, const ViewerMapping& mapping) const {
    switch (hitTest(point, mapping).handle) {
    case Handle::None: return Qt::ArrowCursor;
    case Handle::Body:
    case Handle::Curve: return Qt::SizeAllCursor;
    default: return Qt::PointingHandCursor;
    }
}

void BezierOverlay::report(BezierPath path, ShapeEdit edit) {
    if (path == path_) {
        return;
    }
    path_ = std::move(path);
    select(shape_, point_);
    if (editHandler_) {
        editHandler_(edit);
    }
}
