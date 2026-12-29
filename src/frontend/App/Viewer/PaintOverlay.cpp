#include "PaintOverlay.h"

#include <QLineF>
#include <QPainter>
#include <QPainterPath>

#include <algorithm>
#include <cmath>

namespace {

constexpr double GrabRadius = 8.0;
constexpr double PointSpacing = 1.5;  // px of the viewer, between two points of a stroke
constexpr double SpacingShare = 0.08; // of the brush, for large ones

double heightOf(const ViewerMapping& mapping) { return (mapping.fromNormalized({0, 1}) - mapping.fromNormalized({0, 0})).y(); }

QPainterPath pathOf(const RotoStroke& stroke, const ViewerMapping& mapping) {
    QPainterPath path;
    for (const RotoStroke::Point& p : stroke.points) {
        const QPointF at = mapping.fromNormalized({p.x, p.y});
        path.elementCount() == 0 ? path.moveTo(at) : path.lineTo(at);
    }
    if (stroke.points.size() == 1) {
        path.lineTo(path.currentPosition() + QPointF(0.01, 0.0)); // a dot
    }
    return path;
}

QColor colourOf(const RotoStroke& stroke) {
    switch (stroke.tool) {
    case RotoStroke::Tool::Paint: {
        const auto part = [&stroke](std::size_t c) { return std::clamp(std::pow(std::max(stroke.colour[c], 0.0F), 1.0F / 2.2F), 0.0F, 1.0F); };
        return QColor::fromRgbF(part(0), part(1), part(2));
    }
    case RotoStroke::Tool::Erase: return {255, 110, 100};
    case RotoStroke::Tool::Clone: return {110, 190, 255};
    case RotoStroke::Tool::Reveal: return {110, 214, 160};
    }
    return {};
}

// Dark below, light above: seen on every picture.
template <typename Draw>
void outlined(QPainter& painter, const QColor& colour, double width, Draw&& draw) {
    painter.setPen(QPen(QColor(0, 0, 0, 160), width + 1.5));
    draw();
    painter.setPen(QPen(colour, width));
    draw();
}

void crosshair(QPainter& painter, const QPointF& at) {
    outlined(painter, QColor(110, 190, 255), 1.25, [&] {
        painter.drawEllipse(at, 6.0, 6.0);
        painter.drawLine(at - QPointF(11, 0), at + QPointF(11, 0));
        painter.drawLine(at - QPointF(0, 11), at + QPointF(0, 11));
    });
}

} // namespace

void PaintOverlay::setStrokes(std::vector<RotoStroke> strokes, int selected) {
    strokes_ = std::move(strokes);
    selected_ = selected < static_cast<int>(strokes_.size()) ? selected : -1;
}

void PaintOverlay::setBrush(const RotoStroke& brush, bool painting) {
    if (drag_ == Drag::Paint) {
        return; // the stroke goes on as it began
    }
    brush_ = brush;
    brush_.points.clear();
    painting_ = painting;
}

QPointF PaintOverlay::sourceOf(const QPointF& at) const {
    if (source_ && drag_ != Drag::Paint) {
        return *source_;
    }
    return at + QPointF(static_cast<double>(brush_.offsetX), static_cast<double>(brush_.offsetY));
}

void PaintOverlay::paint(QPainter& painter, const ViewerMapping& mapping) const {
    if (!mapping.isValid()) {
        return;
    }
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setBrush(Qt::NoBrush);
    for (int i = 0; i < static_cast<int>(strokes_.size()); ++i) {
        const RotoStroke& stroke = strokes_[static_cast<std::size_t>(i)];
        if (!stroke.visible || (painting_ && i != selected_)) {
            continue; // while painting the picture shows them
        }
        const QPainterPath path = pathOf(stroke, mapping);
        outlined(painter, i == selected_ ? QColor(255, 196, 64) : QColor(230, 230, 230, 200), i == selected_ ? 1.75 : 1.0,
                 [&] { painter.drawPath(path); });
        if (i == selected_ && !painting_ && stroke.tool == RotoStroke::Tool::Clone) {
            crosshair(painter, mapping.fromNormalized({stroke.points.front().x + stroke.offsetX, stroke.points.front().y + stroke.offsetY}));
        }
    }
    if (painting_) {
        const double radius = std::max(0.5 * static_cast<double>(brush_.size) * heightOf(mapping), 1.0);
        if (drag_ == Drag::Paint) {
            QColor colour = colourOf(brush_);
            colour.setAlphaF(0.55F * std::max(brush_.opacity, 0.2F));
            painter.setPen(QPen(colour, 2.0 * radius, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            painter.drawPath(pathOf(brush_, mapping));
        }
        if (hovering_ || drag_ == Drag::Paint) {
            const QPointF at = mapping.fromNormalized(last_);
            outlined(painter, QColor(240, 240, 240), 1.0, [&] { painter.drawEllipse(at, radius, radius); });
            if (clones()) {
                crosshair(painter, mapping.fromNormalized(sourceOf(last_)));
            }
        }
    }
    painter.restore();
}

int PaintOverlay::strokeAt(const QPointF& point, const ViewerMapping& mapping) const {
    // The one on top first.
    for (int i = static_cast<int>(strokes_.size()) - 1; i >= 0; --i) {
        const RotoStroke& stroke = strokes_[static_cast<std::size_t>(i)];
        if (!stroke.visible) {
            continue;
        }
        const double reach = std::max(GrabRadius, 0.5 * static_cast<double>(stroke.size) * heightOf(mapping));
        QPointF from = mapping.fromNormalized({stroke.points.front().x, stroke.points.front().y});
        for (const RotoStroke::Point& p : stroke.points) {
            const QPointF to = mapping.fromNormalized({p.x, p.y});
            const QPointF edge = to - from;
            const double length = QPointF::dotProduct(edge, edge);
            const double t = length > 0.0 ? std::clamp(QPointF::dotProduct(point - from, edge) / length, 0.0, 1.0) : 0.0;
            if (QLineF(from + edge * t, point).length() <= reach) {
                return i;
            }
            from = to;
        }
    }
    return -1;
}

bool PaintOverlay::onSource(const QPointF& point, const ViewerMapping& mapping) const {
    if (selected_ < 0) {
        return false;
    }
    const RotoStroke& stroke = strokes_[static_cast<std::size_t>(selected_)];
    const RotoStroke::Point& first = stroke.points.front();
    return stroke.visible && stroke.tool == RotoStroke::Tool::Clone &&
           QLineF(mapping.fromNormalized({first.x + stroke.offsetX, first.y + stroke.offsetY}), point).length() <= GrabRadius;
}

void PaintOverlay::addPoint(const QPointF& point, const ViewerMapping& mapping) {
    const double spacing = std::max(PointSpacing, SpacingShare * static_cast<double>(brush_.size) * heightOf(mapping));
    if (!brush_.points.empty()) {
        const RotoStroke::Point& before = brush_.points.back();
        if (QLineF(mapping.fromNormalized({before.x, before.y}), point).length() < spacing) {
            return;
        }
    }
    const QPointF at = mapping.toNormalized(point);
    brush_.points.push_back({static_cast<float>(at.x()), static_cast<float>(at.y()), 1.0F});
}

bool PaintOverlay::press(const QPointF& point, const ViewerMapping& mapping, Qt::KeyboardModifiers modifiers) {
    drag_ = Drag::None;
    if (!mapping.isValid()) {
        return false;
    }
    last_ = mapping.toNormalized(point);
    if (painting_) {
        if (clones() && (modifiers & Qt::ControlModifier)) {
            source_ = last_;
            return true;
        }
        if (clones() && source_) {
            brush_.offsetX = static_cast<float>(source_->x() - last_.x());
            brush_.offsetY = static_cast<float>(source_->y() - last_.y());
            source_.reset();
        }
        drag_ = Drag::Paint;
        brush_.points.clear();
        addPoint(point, mapping);
        return true;
    }
    if (onSource(point, mapping)) {
        drag_ = Drag::Source;
        return true;
    }
    const int hit = strokeAt(point, mapping);
    if (hit != selected_) {
        selected_ = hit;
        if (handlers_.selected) {
            handlers_.selected(hit);
        }
    }
    drag_ = hit >= 0 ? Drag::Stroke : Drag::None;
    return hit >= 0;
}

void PaintOverlay::move(const QPointF& point, const ViewerMapping& mapping, Qt::KeyboardModifiers) {
    const QPointF at = mapping.toNormalized(point);
    const QPointF delta = at - last_;
    last_ = at;
    if (drag_ == Drag::Paint) {
        addPoint(point, mapping);
    } else if (drag_ == Drag::Stroke && !delta.isNull() && handlers_.moved) {
        handlers_.moved(selected_, delta);
    } else if (drag_ == Drag::Source && handlers_.sourceMoved) {
        handlers_.sourceMoved(selected_, at);
    }
}

void PaintOverlay::release(const QPointF&, const ViewerMapping&) {
    const bool painted = drag_ == Drag::Paint && !brush_.points.empty();
    drag_ = Drag::None;
    if (painted) {
        RotoStroke stroke = brush_;
        brush_.points.clear();
        if (handlers_.painted) {
            handlers_.painted(stroke);
        }
    }
}

Qt::CursorShape PaintOverlay::cursorAt(const QPointF& point, const ViewerMapping& mapping) const {
    if (painting_) {
        return Qt::CrossCursor;
    }
    return onSource(point, mapping) ? Qt::PointingHandCursor : strokeAt(point, mapping) >= 0 ? Qt::SizeAllCursor : Qt::ArrowCursor;
}

bool PaintOverlay::hover(const QPointF& point, const ViewerMapping& mapping) {
    last_ = mapping.toNormalized(point);
    hovering_ = true;
    return painting_;
}
