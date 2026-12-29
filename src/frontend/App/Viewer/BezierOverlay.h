#pragma once

#include "ViewerOverlay.h"
#include "backend/Effects/Roto/RotoDocument.h"

#include <functional>
#include <vector>

// Handles of a Roto node in the viewer: its shapes as shown at this frame. All
// are drawn, the selected one with its points, tangent and feather handles.
//
//   drag a point / a handle   move it (Alt: break the point's handles)
//   drag a feather handle     how far the edge runs out at the point
//   drag inside a shape       move the shape
//   Ctrl + click on a curve   insert a point; on a point: remove it
//   Shift + click             add a point to the end of the selected open shape
//
// Every change is shown at once and reported as a ShapeEdit; the owner applies
// it to the document and hands the shapes back with setPath().
class BezierOverlay final : public ViewerOverlay {
public:
    using EditHandler = std::function<void(const ShapeEdit&)>;
    using SelectionHandler = std::function<void(int shape, int point)>;

    enum class Handle { None, Point, In, Out, Feather, Curve, Body };
    struct Hit {
        Handle handle = Handle::None;
        int shape = 0;
        int point = 0;  // the point, for Curve the segment
        float t = 0.0F; // position on the segment
    };

    explicit BezierOverlay(BezierPath path) : path_(std::move(path)) {}

    void setPath(BezierPath path);
    const BezierPath& path() const noexcept { return path_; }
    void setEditHandler(EditHandler handler) { editHandler_ = std::move(handler); }
    void setSelectionHandler(SelectionHandler handler) { selectionHandler_ = std::move(handler); }
    void select(int shape, int point = 0);

    Hit hitTest(const QPointF& point, const ViewerMapping& mapping) const;
    QPointF handlePosition(const Hit& hit, const ViewerMapping& mapping) const;

    void paint(QPainter& painter, const ViewerMapping& mapping) const override;
    bool press(const QPointF& point, const ViewerMapping& mapping,
               Qt::KeyboardModifiers modifiers) override;
    void move(const QPointF& point, const ViewerMapping& mapping,
              Qt::KeyboardModifiers modifiers) override;
    void release(const QPointF& point, const ViewerMapping& mapping) override;
    Qt::CursorShape cursorAt(const QPointF& point, const ViewerMapping& mapping) const override;

    static constexpr double HandleRadius = 7.0;
    static constexpr double FeatherReach = 16.0; // of the handle without feather

private:
    std::vector<QPointF> outline(int shape, const ViewerMapping& mapping) const;
    // Out of the shape at a point, length 1.
    QPointF outward(int shape, int point, const ViewerMapping& mapping) const;
    // `path`: with the edit.
    void report(BezierPath path, ShapeEdit edit);

    BezierPath path_;
    EditHandler editHandler_;
    SelectionHandler selectionHandler_;
    int shape_ = 0;
    int point_ = 0;
    // The drag: grabbed handle, path and pointer at the press.
    Hit grabbed_;
    BezierPath pressPath_;
    QPointF pressPoint_;
};
