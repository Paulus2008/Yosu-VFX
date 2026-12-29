#include "RotoShape.h"

#include <QJsonArray>

#include <algorithm>
#include <cmath>

namespace {

// The animated values of a point, in one order.
constexpr std::array<float BezierPoint::*, 7> Values{&BezierPoint::x,    &BezierPoint::y,    &BezierPoint::inX,    &BezierPoint::inY,
                                                     &BezierPoint::outX, &BezierPoint::outY, &BezierPoint::feather};

BezierPath pathOf(const RotoShape::Points& points, bool closed) {
    BezierPath path;
    path.shapes.push_back({points, closed, ShapeCombine::Add});
    return path;
}

// Slope at a key between two others: the harmonic mean, 0 at a turning point,
// so no point leaves the range of its poses.
float joined(float one, float other) { return one * other <= 0.0F ? 0.0F : 2.0F * one * other / (one + other); }

} // namespace

RotoShape::RotoShape(BezierShape shape) : closed(shape.closed), combine(shape.combine), poses_{std::move(shape.points)} {}

RotoShape::Points RotoShape::at(double frame) const {
    const std::vector<Keyframe>& keys = timing_.keys();
    const auto after = std::upper_bound(keys.begin(), keys.end(), frame,
                                        [](double at, const Keyframe& key) { return at < static_cast<double>(key.frame); });
    if (after == keys.begin()) {
        return poses_.front();
    }
    const auto i = static_cast<std::size_t>(after - keys.begin()) - 1;
    if (after == keys.end() || keys[i].interpolation == KeyframeInterpolation::Hold) {
        return poses_[i];
    }
    Points result = poses_[i];
    const Points& next = poses_[i + 1];
    if (keys[i].interpolation != KeyframeInterpolation::EaseInOut) {
        const float share = timing_.sample(frame) - static_cast<float>(i);
        for (std::size_t p = 0; p < result.size(); ++p) {
            for (const auto value : Values) {
                result[p].*value += (next[p].*value - result[p].*value) * share;
            }
        }
        return result;
    }
    const auto length = static_cast<float>(keys[i + 1].frame - keys[i].frame);
    const float before = i > 0 ? static_cast<float>(keys[i].frame - keys[i - 1].frame) : 0.0F;
    const float later = i + 2 < keys.size() ? static_cast<float>(keys[i + 2].frame - keys[i + 1].frame) : 0.0F;
    const auto x = static_cast<float>(frame - static_cast<double>(keys[i].frame));
    for (std::size_t p = 0; p < result.size(); ++p) {
        for (const auto value : Values) {
            const float a = result[p].*value;
            const float b = next[p].*value;
            const float slope = (b - a) / length;
            const float in = before > 0.0F ? joined((a - poses_[i - 1][p].*value) / before, slope) : slope;
            const float out = later > 0.0F ? joined(slope, (poses_[i + 2][p].*value - b) / later) : slope;
            const float c = (3.0F * slope - 2.0F * in - out) / length;
            const float d = (in + out - 2.0F * slope) / (length * length);
            result[p].*value = a + x * (in + x * (c + x * d));
        }
    }
    return result;
}

void RotoShape::rebuild(std::vector<std::pair<Keyframe, Points>> keys) {
    std::stable_sort(keys.begin(), keys.end(), [](const auto& a, const auto& b) { return a.first.frame < b.first.frame; });
    // Of two keys on one frame the later one counts.
    std::vector<std::pair<Keyframe, Points>> kept;
    for (auto& key : keys) {
        if (!kept.empty() && kept.back().first.frame == key.first.frame) {
            kept.pop_back();
        }
        kept.push_back(std::move(key));
    }
    timing_ = {};
    poses_.clear();
    for (auto& [key, points] : kept) {
        key.value = static_cast<float>(poses_.size());
        timing_.set(key);
        poses_.push_back(std::move(points));
    }
}

void RotoShape::set(const Points& points, std::int64_t frame, Edit edit) {
    if (static_cast<int>(points.size()) != pointCount()) {
        return;
    }
    if (edit == Edit::Ripple) {
        const Points now = at(static_cast<double>(frame));
        for (Points& pose : poses_) {
            for (std::size_t p = 0; p < pose.size(); ++p) {
                for (const auto value : Values) {
                    pose[p].*value += points[p].*value - now[p].*value;
                }
            }
        }
    } else if (timing_.isEmpty()) {
        poses_.front() = points;
    } else {
        if (!hasKey(frame)) {
            toggleKey(frame);
        }
        poses_[static_cast<std::size_t>(timing_.at(frame)->value)] = points;
    }
    // What is no value belongs to the point at all times.
    for (Points& pose : poses_) {
        for (std::size_t p = 0; p < pose.size(); ++p) {
            pose[p].broken = points[p].broken;
            pose[p].follow = points[p].follow;
        }
    }
}

void RotoShape::toggleKey(std::int64_t frame) {
    if (timing_.isEmpty()) {
        timing_.set(frame, 0.0F, KeyframeInterpolation::EaseInOut);
        return;
    }
    std::vector<std::pair<Keyframe, Points>> keys;
    const Points now = at(static_cast<double>(frame));
    for (const Keyframe& key : timing_.keys()) {
        if (key.frame != frame) {
            keys.emplace_back(key, poses_[static_cast<std::size_t>(key.value)]);
        }
    }
    if (hasKey(frame)) {
        if (keys.empty()) {
            timing_ = {};
            return;
        }
    } else {
        // As the key before it goes on.
        Keyframe key = timing_.keys().front();
        for (const Keyframe& earlier : timing_.keys()) {
            key = earlier.frame < frame ? earlier : key;
        }
        key.frame = frame;
        keys.emplace_back(key, now);
    }
    rebuild(std::move(keys));
}

void RotoShape::setInterpolation(std::int64_t frame, KeyframeInterpolation interpolation) {
    if (const Keyframe* key = timing_.at(frame)) {
        Keyframe changed = *key;
        changed.interpolation = interpolation;
        timing_.set(changed);
    }
}

void RotoShape::setTiming(const KeyframeTrack& timing) {
    const std::vector<Keyframe>& old = timing_.keys();
    const std::vector<Keyframe>& keys = timing.keys();
    if (keys.empty() || old.empty()) {
        return;
    }
    std::vector<std::pair<Keyframe, Points>> next;
    for (std::size_t i = 0; i < keys.size(); ++i) {
        // Moved keys keep their pose; a new one takes the shape of its frame.
        const Keyframe* same = keys.size() == old.size() ? &old[i] : timing_.at(keys[i].frame);
        next.emplace_back(keys[i], same ? poses_[static_cast<std::size_t>(same->value)] : at(static_cast<double>(keys[i].frame)));
    }
    rebuild(std::move(next));
}

void RotoShape::placeKeys(const std::function<std::int64_t(std::int64_t)>& place) {
    std::vector<std::pair<Keyframe, Points>> keys;
    for (Keyframe key : timing_.keys()) {
        const auto pose = static_cast<std::size_t>(key.value);
        key.frame = place(key.frame);
        keys.emplace_back(key, poses_[pose]);
    }
    if (!keys.empty()) {
        rebuild(std::move(keys));
    }
}

int RotoShape::insertPoint(int segment, float t) {
    int inserted = -1;
    for (Points& pose : poses_) {
        BezierPath path = pathOf(pose, closed);
        inserted = path.insertPoint(0, segment, t);
        if (inserted < 0) {
            return -1;
        }
        pose = std::move(path.shapes.front().points);
    }
    return inserted;
}

bool RotoShape::removePoint(int point) {
    if (point < 0 || point >= pointCount() || pointCount() <= 2) {
        return false;
    }
    change([point](Points& points) { points.erase(points.begin() + point); });
    return true;
}

void RotoShape::appendPoint(const BezierPoint& point) {
    change([&point](Points& points) { points.push_back(point); });
}

void RotoShape::change(const std::function<void(Points&)>& change) { std::for_each(poses_.begin(), poses_.end(), change); }

QJsonObject RotoShape::toJson() const {
    QJsonArray poses;
    for (const Points& pose : poses_) {
        poses.append(BezierPath::pointsToJson(pose));
    }
    QJsonObject object{{QStringLiteral("name"), name},
                       {QStringLiteral("layer"), layer},
                       {QStringLiteral("closed"), closed},
                       {QStringLiteral("combine"), static_cast<int>(combine)},
                       {QStringLiteral("visible"), visible},
                       {QStringLiteral("follow"), follow},
                       {QStringLiteral("poses"), poses}};
    if (!timing_.isEmpty()) {
        object.insert(QStringLiteral("timing"), timing_.toJson());
    }
    return object;
}

std::optional<RotoShape> RotoShape::fromJson(const QJsonObject& object) {
    RotoShape shape;
    shape.name = object.value(QStringLiteral("name")).toString();
    shape.layer = std::max(0, object.value(QStringLiteral("layer")).toInt());
    shape.closed = object.value(QStringLiteral("closed")).toBool(true);
    shape.combine = static_cast<ShapeCombine>(std::clamp(object.value(QStringLiteral("combine")).toInt(), 0, 2));
    shape.visible = object.value(QStringLiteral("visible")).toBool(true);
    shape.follow = object.value(QStringLiteral("follow")).toBool();
    std::vector<Points> poses;
    for (const QJsonValue& value : object.value(QStringLiteral("poses")).toArray()) {
        poses.push_back(BezierPath::pointsFromJson(value.toArray()));
        if (poses.back().size() < 2 || poses.back().size() != poses.front().size()) {
            return std::nullopt;
        }
    }
    const KeyframeTrack timing = KeyframeTrack::fromJson(object.value(QStringLiteral("timing")).toArray());
    if (poses.empty() || poses.size() != std::max<std::size_t>(1, timing.keys().size())) {
        return std::nullopt;
    }
    if (timing.isEmpty()) {
        shape.poses_ = std::move(poses);
        return shape;
    }
    std::vector<std::pair<Keyframe, Points>> keys;
    for (std::size_t i = 0; i < poses.size(); ++i) {
        keys.emplace_back(timing.keys()[i], std::move(poses[i]));
    }
    shape.rebuild(std::move(keys));
    return shape;
}
