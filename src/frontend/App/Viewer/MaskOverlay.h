#pragma once

#include "ViewerOverlay.h"

#include <QString>

#include <functional>
#include <optional>
#include <vector>

// On-screen handles of a mask node (mask.rectangle, mask.ellipse,
// mask.spline, mask.gradient) in the viewer. It shows the mask's values at the current
// frame and turns drags into value edits (index into the node's values,
// new value), which the owner applies like edits in the node's parameter
// editor (keyframes included) and then hands back with setValues().
//
//   Rectangle / ellipse: drag inside = move the centre, corners and edges =
//   size (the opposite side stays; Alt: around the centre), the round
//   handle above = rotation (Shift: 15 degree steps).
//   Spline: drag a point = move it, drag inside = move all points.
//   Gradient: drag its line = move it, the round handle = rotation; the
//   handle is on the side that is covered.
//
// Coordinates are those of the mask kernels: 0..1 of the clip picture,
// y down, sizes relative to the picture, rotation in picture pixels.
class MaskOverlay final : public ViewerOverlay {
public:
    enum class Kind { Rectangle, Ellipse, Spline, Gradient };
    struct Edit {
        int index = 0;
        float value = 0.0F;
        bool operator==(const Edit& other) const {
            return index == other.index && value == other.value;
        }
    };
    using EditHandler = std::function<void(const std::vector<Edit>& edits)>;

    // The handle under a point (tests and cursors).
    enum class Handle { None, Body, Corner, Edge, Rotation, Point };
    struct Hit {
        Handle handle = Handle::None;
        int index = 0; // corner/edge 0..3 (TL, TR, BR, BL / T, R, B, L), point index
    };

    // The overlay kind of a catalog effect, none for other effects.
    static std::optional<Kind> kindOf(const QString& effectId);

    MaskOverlay(Kind kind, std::vector<float> values);

    Kind kind() const noexcept { return kind_; }
    // The values at the current frame (after an edit was applied).
    void setValues(std::vector<float> values);
    const std::vector<float>& values() const noexcept { return values_; }
    void setEditHandler(EditHandler handler);

    Hit hitTest(const QPointF& point, const ViewerMapping& mapping) const;
    // Where a handle is drawn, widget coordinates (tests).
    QPointF handlePosition(const Hit& hit, const ViewerMapping& mapping) const;

    void paint(QPainter& painter, const ViewerMapping& mapping) const override;
    bool press(const QPointF& point, const ViewerMapping& mapping,
               Qt::KeyboardModifiers modifiers) override;
    void move(const QPointF& point, const ViewerMapping& mapping,
              Qt::KeyboardModifiers modifiers) override;
    void release(const QPointF& point, const ViewerMapping& mapping) override;
    Qt::CursorShape cursorAt(const QPointF& point, const ViewerMapping& mapping) const override;

    // Value indices of the mask nodes (catalog layout, MaskEffects.cpp).
    static constexpr int CenterX = 0;
    static constexpr int CenterY = 1;
    static constexpr int Width = 2;
    static constexpr int Height = 3;
    static constexpr int Rotation = 4;
    static constexpr int SplineCount = 0;
    static constexpr int SplineFirstPoint = 4; // then x, y per point
    // Pick radius and rotation handle distance, logical px.
    static constexpr double HandleRadius = 7.0;
    static constexpr double RotationDistance = 28.0;

private:
    struct Frame; // the shape in picture pixels
    Frame shapeFrame(const std::vector<float>& values, const ViewerMapping& mapping) const;
    std::size_t rotationIndex() const;
    int pointCount() const;
    std::vector<QPointF> splineOutline(const ViewerMapping& mapping) const;
    void emitEdits(std::vector<Edit> edits);

    Kind kind_;
    std::vector<float> values_;
    EditHandler editHandler_;
    // The drag: grabbed handle, values and pointer at the press.
    Hit grabbed_;
    std::vector<float> pressValues_;
    QPointF pressPoint_;
};
