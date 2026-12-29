#pragma once

#include "RotoShape.h"
#include "RotoStroke.h"

#include <QJsonObject>

#include <memory>

// What a Roto node (shapes) or a RotoPaint node (strokes) holds, sorted into
// layers. Immutable once in a node (EffectInstance::roto): an edit makes a new
// one, so undo and the compiled chains share it.
//
// Positions are kept as they were before the tracker: "shown" is where they are
// at a frame (RotoMotion). A point follows the tracker if it, its shape or its
// layer is bound to it.
struct RotoLayer {
    QString name;
    bool visible = true;
    bool follow = false;

    bool operator==(const RotoLayer& o) const { return name == o.name && visible == o.visible && follow == o.follow; }
};

// What the viewer does to a shape, in shown positions.
struct ShapeEdit {
    enum class Kind { Move, Insert, Remove, Append };
    Kind kind = Kind::Move;
    int shape = 0;
    int point = 0;             // Remove; Insert: the segment
    float t = 0.0F;            // Insert: where on it
    RotoShape::Points points;  // Move: all of them; Append: the new one
};

struct RotoDocument {
    std::vector<RotoLayer> layers{RotoLayer()}; // never empty
    std::vector<RotoShape> shapes;
    std::vector<RotoStroke> strokes;

    // The shapes a new Roto node starts with.
    static RotoDocument ellipse() { return ofPath(BezierPath::ellipse()); }
    static RotoDocument ofPath(const BezierPath& path);

    // All shapes as shown at `frame` + `t`, in their order.
    BezierPath shown(std::int64_t frame, const RotoMotion& motion, float t = 0.0F) const;
    // Only what is rendered.
    BezierPath rendered(std::int64_t frame, const RotoMotion& motion, float t = 0.0F) const;
    // The strokes of `frame`, moved, in the order they are painted.
    std::vector<RotoStroke> strokesAt(std::int64_t frame, const RotoMotion& motion) const;

    // Stroke `index` moved, whether it is shown at a frame or not.
    RotoStroke shownStroke(std::size_t index, const RotoMotion& motion) const;

    // Shape `index` with these shown points at `frame`.
    void setShown(int index, const RotoShape::Points& points, std::int64_t frame, const RotoMotion& motion, RotoShape::Edit edit);
    // Removing one of the last two points removes the shape (not the only one).
    void apply(const ShapeEdit& edit, std::int64_t frame, const RotoMotion& motion, RotoShape::Edit mode);
    // A stroke as it was drawn over the picture.
    void appendShown(RotoStroke stroke, const RotoMotion& motion);
    void moveShown(std::size_t stroke, float dx, float dy, const RotoMotion& motion);
    // Where the clone `stroke` takes its first point from.
    void setShownSource(std::size_t stroke, const BezierPath::Vertex& source, const RotoMotion& motion);
    // A change of what is bound: nothing jumps at the frame of `motion`.
    void bind(const std::function<void(RotoDocument&)>& change, const RotoMotion& motion);
    // Takes layer `index` away; what is on it goes to the first one left.
    void removeLayer(int index);

    bool isAnimated() const;
    std::vector<std::int64_t> keyFrames() const;
    RotoDocument withKeysMoved(const std::function<std::int64_t(std::int64_t)>& place) const;

    QJsonObject toJson() const;
    static std::shared_ptr<const RotoDocument> fromJson(const QJsonObject& object);
    bool operator==(const RotoDocument& o) const { return layers == o.layers && shapes == o.shapes && strokes == o.strokes; }

private:
    const RotoLayer& layerOf(int index) const { return layers[static_cast<std::size_t>(index) < layers.size() ? static_cast<std::size_t>(index) : 0]; }
    bool follows(const RotoShape& shape, const BezierPoint& point) const { return point.follow || shape.follow || layerOf(shape.layer).follow; }
    bool follows(const RotoStroke& stroke) const { return stroke.follow || layerOf(stroke.layer).follow; }
    BezierShape shownShape(const RotoShape& shape, std::int64_t frame, const RotoMotion& motion, float t) const;
};
