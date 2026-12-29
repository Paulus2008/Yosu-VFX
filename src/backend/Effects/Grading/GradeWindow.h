#pragma once

#include "GradeFrame.h"
#include "backend/Effects/Stack/EffectStack.h"

#include <QJsonObject>

// The power window of a grade stage: where in the picture it works. The shape is
// a mask node of the catalog with its values, keys and Bézier points
// (EffectInstance), so the viewer's handles, key frames and the kernels are those
// of the mask nodes; `inverted` in its values grades the outside. It can follow
// a tracker of the clip's graph, wired there or not.
struct GradeWindow {
    enum class Kind { None, Circle, Rectangle, Path, Gradient };

    EffectStack shape; // empty, or the one mask node
    int tracker = 0;   // node id in the clip's graph; 0 = none

    static GradeWindow of(Kind kind);
    static QString effectOf(Kind kind);

    Kind kind() const;
    bool isActive() const { return kind() != Kind::None; }
    const EffectInstance* node() const { return shape.isEmpty() ? nullptr : &shape.instances().front(); }
    // Whether the picture of the window changes with the frame.
    bool isTimeDependent() const { return isActive() && (tracker != 0 || shape.isAnimated()); }

    std::optional<MotionMatrix> motion(const GradeFrame& frame) const;
    // The mask of the window in place of the current picture.
    void append(EffectChain* chain, const GradeFrame& frame) const;

    // The values as they are seen at `frame`, moved with the tracker as far as a
    // shift, a turn and a scale tell it; and the change of a value there as one of the
    // window (index, value), for the handles in the viewer.
    std::vector<float> shownValues(const GradeFrame& frame) const;
    std::vector<std::pair<int, float>> ownValues(const std::vector<std::pair<int, float>>& shown, const GradeFrame& frame) const;

    // Changes of its own values as seen at `frame`. A window with keys gets a key
    // there for every value that is keyed.
    void edit(const std::vector<std::pair<int, float>>& changes, std::int64_t frame);
    void edit(const ShapeEdit& change, const GradeFrame& frame);
    // One key for all of the window at a frame: place, size, turn, softness, or the
    // points of the path.
    bool hasKey(std::int64_t frame) const;
    void toggleKey(std::int64_t frame);
    std::vector<std::int64_t> keyFrames() const;
    // How a key runs to the next one; a path knows only its own way (Linear).
    KeyframeInterpolation interpolationAt(std::int64_t frame) const;
    void setInterpolation(std::int64_t frame, KeyframeInterpolation interpolation);
    std::shared_ptr<const RotoDocument> path() const;

    QJsonObject toJson() const;
    static GradeWindow fromJson(const QJsonObject& object);

    bool operator==(const GradeWindow& o) const { return tracker == o.tracker && shape == o.shape; }
    bool operator!=(const GradeWindow& o) const { return !(*this == o); }
};
