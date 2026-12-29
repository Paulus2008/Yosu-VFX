#pragma once

#include "ViewerOverlay.h"
#include "backend/Tracking/Model/Corners.h"

#include <QPointF>

#include <functional>
#include <vector>

// The four corners of a surface in the viewer: those of a Planar Tracker and
// the To corners of a Corner Pin. Drag a corner to move it, drag inside to move
// all four. Every change is reported as the whole new corners; the owner
// applies it and hands it back with setCorners().
class CornersOverlay final : public ViewerOverlay {
public:
    using EditHandler = std::function<void(const Corners&)>;
    static constexpr int None = -1;
    static constexpr int Body = 4; // after the corners 0..3

    explicit CornersOverlay(const Corners& corners) : corners_(corners) {}

    void setCorners(const Corners& corners) { corners_ = corners; }
    const Corners& corners() const noexcept { return corners_; }
    // Dashed: the surface was not followed here.
    void setCertain(bool certain) { certain_ = certain; }
    void setEditHandler(EditHandler handler) { editHandler_ = std::move(handler); }

    int hitTest(const QPointF& point, const ViewerMapping& mapping) const;
    QPointF cornerPosition(int corner, const ViewerMapping& mapping) const;

    void paint(QPainter& painter, const ViewerMapping& mapping) const override;
    bool press(const QPointF& point, const ViewerMapping& mapping, Qt::KeyboardModifiers modifiers) override;
    void move(const QPointF& point, const ViewerMapping& mapping, Qt::KeyboardModifiers modifiers) override;
    void release(const QPointF& point, const ViewerMapping& mapping) override;
    Qt::CursorShape cursorAt(const QPointF& point, const ViewerMapping& mapping) const override;

    static constexpr double HandleRadius = 8.0;

private:
    Corners corners_;
    bool certain_ = true;
    EditHandler editHandler_;
    int grabbed_ = None;
    Corners pressCorners_{};
    QPointF pressPoint_;
};
