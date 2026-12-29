#pragma once

#include "ViewerOverlay.h"
#include "backend/Effects/Roto/RotoStroke.h"

#include <functional>
#include <optional>

// The strokes of a RotoPaint node in the viewer, as shown at this frame.
//
//   painting   drag: a new stroke with the brush; Clone: Ctrl + click says
//              where it takes its picture from
//   editing    click a stroke to select it, drag to move it; drag the
//              crosshair of a clone to move its source
//
// The brush and the strokes come from the owner, which applies what is
// reported and hands the strokes back.
class PaintOverlay final : public ViewerOverlay {
public:
    struct Handlers {
        std::function<void(const RotoStroke&)> painted; // the brush with points
        std::function<void(int stroke)> selected;       // -1: none
        std::function<void(int stroke, const QPointF& delta)> moved; // since the last call, 0..1
        std::function<void(int stroke, const QPointF& source)> sourceMoved;
    };

    explicit PaintOverlay(Handlers handlers) : handlers_(std::move(handlers)) {}

    // Those not rendered here (range, eye) come as invisible.
    void setStrokes(std::vector<RotoStroke> strokes, int selected);
    void setBrush(const RotoStroke& brush, bool painting);
    // Where a clone takes its picture from, while the pointer is at `at`.
    QPointF sourceOf(const QPointF& at) const; // 0..1

    void paint(QPainter& painter, const ViewerMapping& mapping) const override;
    bool press(const QPointF& point, const ViewerMapping& mapping, Qt::KeyboardModifiers modifiers) override;
    void move(const QPointF& point, const ViewerMapping& mapping, Qt::KeyboardModifiers modifiers) override;
    void release(const QPointF& point, const ViewerMapping& mapping) override;
    Qt::CursorShape cursorAt(const QPointF& point, const ViewerMapping& mapping) const override;
    bool hover(const QPointF& point, const ViewerMapping& mapping) override;

private:
    enum class Drag { None, Paint, Stroke, Source };

    int strokeAt(const QPointF& point, const ViewerMapping& mapping) const;
    bool onSource(const QPointF& point, const ViewerMapping& mapping) const;
    bool clones() const { return painting_ && brush_.tool == RotoStroke::Tool::Clone; }
    void addPoint(const QPointF& point, const ViewerMapping& mapping);

    Handlers handlers_;
    std::vector<RotoStroke> strokes_;
    int selected_ = -1;
    RotoStroke brush_; // with the points of the stroke being painted
    bool painting_ = false;
    std::optional<QPointF> source_; // picked, until the next stroke starts
    Drag drag_ = Drag::None;
    QPointF last_;                  // pointer, 0..1
    bool hovering_ = false;
};
