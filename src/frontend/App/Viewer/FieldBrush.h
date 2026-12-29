#pragma once

#include "backend/Scene3D/Model/Scene3D.h"
#include "backend/Scene3D/Render/Gizmo.h"
#include "backend/Simulation/Fields/FieldStrokes.h"

#include <QPointF>

#include <cstdint>
#include <functional>
#include <optional>
#include <string>
#include <vector>

class QPainter;

// The 3D brush of a PaintField node in the 3D view: strokes on what lies under the pointer,
// in the air at the depth of the stroke, or of the middle of the field. It draws what is
// painted and hands back the new text of the node, once for a stroke. No scene is evaluated
// and nothing simulated while it is drawn.
class FieldBrush final {
public:
    struct Setup {
        int node = -1;      // PaintField
        int container = -1; // the space it paints in is that of this simulation
        std::string text;   // FieldStrokes
        FieldStroke brush;  // without points
        Vec3 centre;
        Vec3 size{1.0F, 1.0F, 1.0F};
        bool vectors = false;
        bool operator==(const Setup& o) const;
    };
    // The world the brush is in, as the view shows it.
    struct World {
        const Scene3D* scene = nullptr;
        const std::vector<Mat4>* places = nullptr;
        GizmoView view;
    };
    using Handler = std::function<bool(int node, const std::string& text)>;

    void setHandler(Handler handler) { handler_ = std::move(handler); }
    // Null: no brush. True: something looks different.
    bool set(const std::optional<Setup>& setup);
    bool isActive() const noexcept { return setup_.has_value(); }
    bool isDrawing() const noexcept { return !stroke_.points.empty(); }
    const FieldStrokes& strokes() const noexcept { return strokes_; }

    void hover(const World& world, const QPointF& at);
    void press(const World& world, const QPointF& at);
    void move(const World& world, const QPointF& at);
    void release();
    void cancel() { stroke_.points.clear(); }
    void removeLast();
    void paint(QPainter& painter, const World& world) const;

private:
    std::optional<Vec3> placeAt(const World& world, const QPointF& at) const; // of the field
    Mat4 toWorld(const World& world) const;
    void hand(FieldStrokes strokes);
    void sample();

    struct Dot {
        Vec3 at;
        Vec3 way; // of vectors
        float share = 0.0F; // of the largest value
    };
    Handler handler_;
    std::optional<Setup> setup_;
    FieldStrokes strokes_;
    std::vector<Dot> dots_; // of what is painted
    FieldStroke stroke_;    // being drawn
    std::optional<Vec3> pointer_;
};
