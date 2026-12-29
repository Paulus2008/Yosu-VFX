#pragma once

#include "RotoMotion.h"
#include "backend/Animation/KeyframeTrack.h"

#include <QJsonObject>
#include <QString>

#include <functional>

// A shape over time: the same points in several poses. The poses are the keys
// of `timing()`, whose value is the number of the pose, so its interpolation is
// how one shape turns into the next: Hold, Linear, EaseInOut = a smooth curve
// of every point through its neighbouring poses, Bezier = as drawn in the curve
// editor. Without keys there is one pose for all times.
class RotoShape final {
public:
    using Points = std::vector<BezierPoint>;
    enum class Edit { Key, Ripple }; // the pose of a frame; all poses by the same amount

    QString name;
    int layer = 0;
    bool closed = true;
    ShapeCombine combine = ShapeCombine::Add;
    bool visible = true;
    bool follow = false; // the tracker moves all of it

    RotoShape() = default;
    explicit RotoShape(BezierShape shape);

    const std::vector<Points>& poses() const noexcept { return poses_; }
    const KeyframeTrack& timing() const noexcept { return timing_; }
    int pointCount() const noexcept { return static_cast<int>(poses_.front().size()); }
    bool isAnimated() const noexcept { return poses_.size() > 1; }
    bool hasKey(std::int64_t frame) const { return timing_.at(frame) != nullptr; }
    // Between frames too (motion blur).
    Points at(double frame) const;
    BezierShape shapeAt(double frame) const { return {at(frame), closed, combine}; }

    // Points as they are at `frame`; the same number, else ignored.
    void set(const Points& points, std::int64_t frame, Edit edit);
    void toggleKey(std::int64_t frame);
    void setInterpolation(std::int64_t frame, KeyframeInterpolation interpolation);
    // Keys moved, added or removed in the curve editor.
    void setTiming(const KeyframeTrack& timing);
    void placeKeys(const std::function<std::int64_t(std::int64_t)>& place);
    // In every pose. The curves stay when a point is inserted.
    int insertPoint(int segment, float t);
    bool removePoint(int point);
    void appendPoint(const BezierPoint& point);
    void change(const std::function<void(Points&)>& change);

    QJsonObject toJson() const;
    // Nothing for data that is no shape.
    static std::optional<RotoShape> fromJson(const QJsonObject& object);

    bool operator==(const RotoShape& o) const {
        return name == o.name && layer == o.layer && closed == o.closed && combine == o.combine && visible == o.visible &&
               follow == o.follow && poses_ == o.poses_ && timing_ == o.timing_;
    }

private:
    void rebuild(std::vector<std::pair<Keyframe, Points>> keys);

    std::vector<Points> poses_{Points()}; // never empty; as many as keys, or one
    KeyframeTrack timing_;
};
