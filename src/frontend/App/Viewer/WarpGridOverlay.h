#pragma once

#include "ViewerOverlay.h"
#include "backend/Effects/Warp/WarpMesh.h"

#include <QPointF>

#include <functional>
#include <vector>

// The points of a Grid Warp in the viewer, with the curves between them.
//
//   click a point         select it and show its handles
//   Shift + click         add it to the selection, or take it out
//   drag a point          move the selected points
//   drag a handle         bend the curves through the point
//
// Every change is reported as the whole new mesh; the owner applies it and
// hands it back with setMesh().
class WarpGridOverlay final : public ViewerOverlay {
public:
    using EditHandler = std::function<void(const WarpMesh&)>;

    enum class Handle { None, Point, U, UBack, V, VBack };
    struct Hit {
        Handle handle = Handle::None;
        int point = 0;
    };

    explicit WarpGridOverlay(WarpMesh mesh) { setMesh(std::move(mesh)); }

    void setMesh(WarpMesh mesh);
    const WarpMesh& mesh() const noexcept { return mesh_; }
    void setEditHandler(EditHandler handler) { editHandler_ = std::move(handler); }
    bool isSelected(int point) const { return selected_[static_cast<std::size_t>(point)] != 0; }

    Hit hitTest(const QPointF& point, const ViewerMapping& mapping) const;
    QPointF handlePosition(const Hit& hit, const ViewerMapping& mapping) const;

    void paint(QPainter& painter, const ViewerMapping& mapping) const override;
    bool press(const QPointF& point, const ViewerMapping& mapping, Qt::KeyboardModifiers modifiers) override;
    void move(const QPointF& point, const ViewerMapping& mapping, Qt::KeyboardModifiers modifiers) override;
    void release(const QPointF& point, const ViewerMapping& mapping) override;
    Qt::CursorShape cursorAt(const QPointF& point, const ViewerMapping& mapping) const override;

    static constexpr double HandleRadius = 7.0;

private:
    WarpMesh mesh_;
    std::vector<char> selected_; // by point
    int active_ = -1;            // the point whose handles show
    EditHandler editHandler_;
    Hit grabbed_;
    WarpMesh pressMesh_;
    QPointF pressPoint_;
};
