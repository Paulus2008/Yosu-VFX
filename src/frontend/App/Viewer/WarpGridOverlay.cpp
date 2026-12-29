#include "WarpGridOverlay.h"

#include <QLineF>
#include <QPainter>
#include <QPolygonF>

#include <algorithm>

namespace {

constexpr WarpGridOverlay::Handle Handles[] = {WarpGridOverlay::Handle::U, WarpGridOverlay::Handle::UBack,
                                               WarpGridOverlay::Handle::V, WarpGridOverlay::Handle::VBack};

} // namespace

void WarpGridOverlay::setMesh(WarpMesh mesh) {
    if (mesh.columns != mesh_.columns || mesh.rows != mesh_.rows) {
        selected_.assign(mesh.points.size(), 0);
        active_ = -1;
        grabbed_ = {};
    }
    mesh_ = std::move(mesh);
}

QPointF WarpGridOverlay::handlePosition(const Hit& hit, const ViewerMapping& mapping) const {
    const WarpPoint& p = mesh_.points[static_cast<std::size_t>(hit.point)];
    QPointF at(p.x, p.y);
    switch (hit.handle) {
    case Handle::U: at += QPointF(p.ux, p.uy); break;
    case Handle::UBack: at -= QPointF(p.ux, p.uy); break;
    case Handle::V: at += QPointF(p.vx, p.vy); break;
    case Handle::VBack: at -= QPointF(p.vx, p.vy); break;
    default: break;
    }
    return mapping.fromNormalized(at);
}

WarpGridOverlay::Hit WarpGridOverlay::hitTest(const QPointF& point, const ViewerMapping& mapping) const {
    if (!mapping.isValid()) {
        return {};
    }
    Hit nearest;
    double distance = HandleRadius;
    const auto consider = [&](const Hit& hit) {
        const double d = QLineF(handlePosition(hit, mapping), point).length();
        if (d < distance) {
            distance = d;
            nearest = hit;
        }
    };
    for (int i = 0; i < static_cast<int>(mesh_.points.size()); ++i) {
        consider({Handle::Point, i});
    }
    if (nearest.handle == Handle::None && active_ >= 0) {
        for (const Handle handle : Handles) {
            consider({handle, active_});
        }
    }
    return nearest;
}

void WarpGridOverlay::paint(QPainter& painter, const ViewerMapping& mapping) const {
    if (!mapping.isValid()) {
        return;
    }
    painter.save();
    painter.setRenderHint(QPainter::Antialiasing, true);
    painter.setBrush(Qt::NoBrush);
    painter.setPen(QPen(QColor(255, 196, 64, 190), 1.0));
    QPolygonF line;
    const auto curve = [&](int steps, auto&& at) {
        line.clear();
        for (int step = 0; step <= steps; ++step) {
            const auto position = at(static_cast<float>(step)).at;
            line << mapping.fromNormalized({position[0], position[1]});
        }
        painter.drawPolyline(line);
    };
    // Few points: more steps between them.
    const int perPatch = std::clamp(64 / std::max(mesh_.columns, mesh_.rows), 3, 12);
    const auto share = 1.0F / static_cast<float>(perPatch);
    for (int row = 0; row < mesh_.rows; ++row) {
        curve((mesh_.columns - 1) * perPatch, [&](float step) { return mesh_.surface(step * share, static_cast<float>(row)); });
    }
    for (int column = 0; column < mesh_.columns; ++column) {
        curve((mesh_.rows - 1) * perPatch, [&](float step) { return mesh_.surface(static_cast<float>(column), step * share); });
    }
    if (active_ >= 0) {
        const QPointF centre = handlePosition({Handle::Point, active_}, mapping);
        for (const Handle handle : Handles) {
            const QPointF end = handlePosition({handle, active_}, mapping);
            painter.setPen(QPen(QColor(230, 230, 230, 200), 1.0));
            painter.drawLine(centre, end);
            painter.setPen(QPen(QColor(20, 20, 20), 1.0));
            painter.setBrush(QColor(110, 214, 160));
            painter.drawEllipse(end, 3.5, 3.5);
        }
    }
    painter.setPen(QPen(QColor(20, 20, 20), 1.0));
    for (int i = 0; i < static_cast<int>(mesh_.points.size()); ++i) {
        painter.setBrush(isSelected(i) ? QColor(255, 196, 64) : QColor(255, 255, 255));
        painter.drawRect(QRectF(handlePosition({Handle::Point, i}, mapping) - QPointF(3, 3), QSizeF(6, 6)));
    }
    painter.restore();
}

bool WarpGridOverlay::press(const QPointF& point, const ViewerMapping& mapping, Qt::KeyboardModifiers modifiers) {
    grabbed_ = hitTest(point, mapping);
    if (grabbed_.handle == Handle::None) {
        return false;
    }
    if (grabbed_.handle == Handle::Point) {
        char& selected = selected_[static_cast<std::size_t>(grabbed_.point)];
        if (modifiers & Qt::ShiftModifier) {
            selected = selected ? 0 : 1;
        } else if (!selected) {
            std::fill(selected_.begin(), selected_.end(), char(0));
            selected_[static_cast<std::size_t>(grabbed_.point)] = 1;
        }
        active_ = grabbed_.point;
    }
    pressMesh_ = mesh_;
    pressPoint_ = point;
    return true;
}

void WarpGridOverlay::move(const QPointF& point, const ViewerMapping& mapping, Qt::KeyboardModifiers) {
    if (grabbed_.handle == Handle::None || !mapping.isValid()) {
        return;
    }
    const QPointF delta = mapping.toNormalized(point) - mapping.toNormalized(pressPoint_);
    const auto dx = static_cast<float>(delta.x());
    const auto dy = static_cast<float>(delta.y());
    WarpMesh next = pressMesh_;
    WarpPoint& p = next.points[static_cast<std::size_t>(grabbed_.point)];
    const float side = grabbed_.handle == Handle::UBack || grabbed_.handle == Handle::VBack ? -1.0F : 1.0F;
    if (grabbed_.handle == Handle::Point) {
        for (std::size_t i = 0; i < next.points.size(); ++i) {
            if (selected_[i]) {
                next.points[i].x += dx;
                next.points[i].y += dy;
            }
        }
    } else if (grabbed_.handle == Handle::U || grabbed_.handle == Handle::UBack) {
        p.ux += side * dx;
        p.uy += side * dy;
    } else {
        p.vx += side * dx;
        p.vy += side * dy;
    }
    if (next == mesh_) {
        return;
    }
    mesh_ = next;
    if (editHandler_) {
        editHandler_(next);
    }
}

void WarpGridOverlay::release(const QPointF&, const ViewerMapping&) {
    grabbed_ = {};
}

Qt::CursorShape WarpGridOverlay::cursorAt(const QPointF& point, const ViewerMapping& mapping) const {
    return hitTest(point, mapping).handle == Handle::None ? Qt::ArrowCursor : Qt::PointingHandCursor;
}
