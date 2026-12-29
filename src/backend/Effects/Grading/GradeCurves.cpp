#include "GradeCurves.h"

#include "backend/Effects/Kernels/GradeKernels.h"

#include <QJsonArray>

#include <algorithm>
#include <cmath>

namespace {

using Points = GradeCurves::Points;

static_assert(GradeProgram::CurveCount == GradeCurveKinds);

constexpr std::array<const char*, GradeCurveKinds> Ids{"luma",    "red",          "green",         "blue", "hueHue", "hueSaturation",
                                                       "hueLuma", "lumaSaturation", "saturationSaturation"};

Points neutralPoints(GradeCurveKind kind) {
    if (!GradeCurves::isPeriodic(kind)) {
        return {{0.0F, GradeCurves::neutral(kind, 0.0F)}, {1.0F, GradeCurves::neutral(kind, 1.0F)}};
    }
    Points points;
    for (int color = 0; color < 6; ++color) {
        points.push_back({static_cast<float>(color) / 6.0F, 0.5F});
    }
    return points;
}

// The curve as pieces: a monotone cubic (Fritsch and Carlson) with the slopes of
// its points worked out once.
class Cubic final {
public:
    Cubic(const Points& points, bool periodic) : points_(points) {
        if (periodic) { // one more round on both sides, enough for the slopes at 0 and 1
            const std::size_t count = points.size();
            points_.clear();
            for (const float turn : {-1.0F, 0.0F, 1.0F}) {
                for (std::size_t i = 0; i < count; ++i) {
                    points_.push_back({points[i].x + turn, points[i].y});
                }
            }
        }
        const std::size_t count = points_.size();
        std::vector<float> rise(count - 1);
        for (std::size_t i = 0; i + 1 < count; ++i) {
            rise[i] = (points_[i + 1].y - points_[i].y) / (points_[i + 1].x - points_[i].x);
        }
        slopes_.resize(count);
        slopes_.front() = rise.front();
        slopes_.back() = rise.back();
        for (std::size_t i = 1; i + 1 < count; ++i) {
            const float left = points_[i].x - points_[i - 1].x;
            const float right = points_[i + 1].x - points_[i].x;
            slopes_[i] = rise[i - 1] * rise[i] <= 0.0F
                ? 0.0F
                : 3.0F * (left + right) / ((2.0F * right + left) / rise[i - 1] + (right + 2.0F * left) / rise[i]);
        }
    }

    float at(float x) const {
        if (x <= points_.front().x) {
            return points_.front().y + slopes_.front() * (x - points_.front().x);
        }
        if (x >= points_.back().x) {
            return points_.back().y + slopes_.back() * (x - points_.back().x);
        }
        const auto next = std::upper_bound(points_.begin(), points_.end(), x, [](float value, const GradeCurves::Point& p) { return value < p.x; });
        const auto i = static_cast<std::size_t>(next - points_.begin()) - 1;
        const float width = points_[i + 1].x - points_[i].x;
        const float t = (x - points_[i].x) / width;
        const float s = 1.0F - t;
        return points_[i].y * s * s * (1.0F + 2.0F * t) + points_[i + 1].y * t * t * (3.0F - 2.0F * t) +
               width * s * t * (slopes_[i] * s - slopes_[i + 1] * t);
    }

private:
    Points points_;
    std::vector<float> slopes_;
};

} // namespace

GradeCurves::GradeCurves() {
    for (int kind = 0; kind < GradeCurveKinds; ++kind) {
        curves_[static_cast<std::size_t>(kind)] = neutralPoints(static_cast<GradeCurveKind>(kind));
    }
}

void GradeCurves::reset(GradeCurveKind kind) { curves_[index(kind)] = neutralPoints(kind); }

void GradeCurves::setPoints(GradeCurveKind kind, Points points) {
    points.erase(std::remove_if(points.begin(), points.end(), [](const Point& p) { return !std::isfinite(p.x) || !std::isfinite(p.y); }),
                 points.end());
    for (Point& point : points) {
        point = {std::clamp(point.x, 0.0F, 1.0F), std::clamp(point.y, 0.0F, 1.0F)};
    }
    std::stable_sort(points.begin(), points.end(), [](const Point& a, const Point& b) { return a.x < b.x; });
    Points kept;
    for (const Point& point : points) {
        const bool joins = isPeriodic(kind) && !kept.empty() && point.x > kept.front().x + 1.0F - SmallestStep;
        if (!joins && kept.size() < MaximumPoints && (kept.empty() || point.x >= kept.back().x + SmallestStep)) {
            kept.push_back(point);
        }
    }
    if (kept.size() < 2) {
        reset(kind);
    } else {
        curves_[index(kind)] = std::move(kept);
    }
}

int GradeCurves::insert(GradeCurveKind kind, const Point& point) {
    Points& points = curves_[index(kind)];
    const auto next = std::lower_bound(points.begin(), points.end(), point.x, [](const Point& p, float x) { return p.x < x; });
    if (points.size() >= MaximumPoints || !(point.x >= 0.0F && point.x <= 1.0F) || !std::isfinite(point.y) ||
        (next != points.end() && next->x - point.x < SmallestStep) || (next != points.begin() && point.x - std::prev(next)->x < SmallestStep) ||
        (isPeriodic(kind) && point.x > points.front().x + 1.0F - SmallestStep)) {
        return -1;
    }
    return static_cast<int>(points.insert(next, {point.x, std::clamp(point.y, 0.0F, 1.0F)}) - points.begin());
}

void GradeCurves::move(GradeCurveKind kind, int point, const Point& to) {
    Points& points = curves_[index(kind)];
    const int count = static_cast<int>(points.size());
    if (point < 0 || point >= count || !std::isfinite(to.x) || !std::isfinite(to.y)) {
        return;
    }
    const auto i = static_cast<std::size_t>(point);
    const float low = point > 0 ? points[i - 1].x + SmallestStep : 0.0F;
    float high = point + 1 < count ? points[i + 1].x - SmallestStep : 1.0F;
    if (isPeriodic(kind) && point + 1 == count) {
        high = std::min(high, points.front().x + 1.0F - SmallestStep);
    }
    points[i] = {std::clamp(to.x, low, std::max(low, high)), std::clamp(to.y, 0.0F, 1.0F)};
}

bool GradeCurves::remove(GradeCurveKind kind, int point) {
    Points& points = curves_[index(kind)];
    if (point < 0 || point >= static_cast<int>(points.size()) || points.size() <= 2) {
        return false;
    }
    points.erase(points.begin() + point);
    return true;
}

float GradeCurves::valueAt(GradeCurveKind kind, float x) const { return Cubic(points(kind), isPeriodic(kind)).at(x); }

Points GradeCurves::sampled(GradeCurveKind kind, int count) const {
    const Cubic curve(points(kind), isPeriodic(kind));
    Points result(static_cast<std::size_t>(std::max(count, 2)));
    for (std::size_t i = 0; i < result.size(); ++i) {
        const float x = static_cast<float>(i) / static_cast<float>(result.size() - 1);
        result[i] = {x, curve.at(x)};
    }
    return result;
}

bool GradeCurves::isNeutral(GradeCurveKind kind) const {
    const Points& curve = points(kind);
    return std::all_of(curve.begin(), curve.end(), [kind](const Point& p) { return p.y == neutral(kind, p.x); });
}

bool GradeCurves::isIdentity() const {
    for (int kind = 0; kind < GradeCurveKinds; ++kind) {
        if (!isNeutral(static_cast<GradeCurveKind>(kind))) {
            return false;
        }
    }
    return true;
}

std::vector<float> GradeCurves::program(bool linear) const {
    int bits = 0;
    std::vector<float> result{linear ? 1.0F : 0.0F, 0.0F};
    for (int i = 0; i < GradeCurveKinds; ++i) {
        const auto kind = static_cast<GradeCurveKind>(i);
        if (isNeutral(kind)) {
            continue;
        }
        bits |= 1 << i;
        const Cubic curve(points(kind), isPeriodic(kind));
        for (std::size_t sample = 0; sample < GradeProgram::CurveSamples; ++sample) {
            result.push_back(curve.at(static_cast<float>(sample) / static_cast<float>(GradeProgram::CurveSegments)));
        }
    }
    result[1] = static_cast<float>(bits);
    return result;
}

std::vector<float> GradeCurves::values() const {
    std::vector<float> values;
    for (const Points& points : curves_) {
        values.push_back(static_cast<float>(points.size()));
        for (const Point& point : points) {
            values.push_back(point.x);
            values.push_back(point.y);
        }
    }
    return values;
}

GradeCurves GradeCurves::fromValues(const std::vector<float>& values) {
    GradeCurves curves;
    std::size_t at = 0;
    for (int kind = 0; kind < GradeCurveKinds && at < values.size(); ++kind) {
        const auto count = static_cast<std::size_t>(std::clamp(values[at++], 0.0F, static_cast<float>(MaximumPoints)));
        Points points;
        for (std::size_t point = 0; point < count && at + 1 < values.size(); ++point, at += 2) {
            points.push_back({values[at], values[at + 1]});
        }
        curves.setPoints(static_cast<GradeCurveKind>(kind), std::move(points));
    }
    return curves;
}

GradeCurves GradeCurves::between(const GradeCurves& a, const GradeCurves& b, float share) {
    GradeCurves result = a;
    const auto mix = [share](float x, float y) { return x + (y - x) * share; };
    for (int index = 0; index < GradeCurveKinds; ++index) {
        const auto kind = static_cast<GradeCurveKind>(index);
        const Points& from = a.points(kind);
        const Points& to = b.points(kind);
        if (from == to) {
            continue;
        }
        Points points;
        if (from.size() == to.size()) {
            for (std::size_t point = 0; point < from.size(); ++point) {
                points.push_back({mix(from[point].x, to[point].x), mix(from[point].y, to[point].y)});
            }
        } else {
            // At the places of both; where these are too many, evenly.
            std::vector<float> places;
            for (const Points* each : {&from, &to}) {
                for (const Point& point : *each) {
                    places.push_back(point.x);
                }
            }
            std::sort(places.begin(), places.end());
            places.erase(std::unique(places.begin(), places.end(), [](float x, float y) { return y - x < SmallestStep; }), places.end());
            if (places.size() > MaximumPoints) {
                places.resize(MaximumPoints);
                for (std::size_t place = 0; place < places.size(); ++place) {
                    places[place] = static_cast<float>(place) / static_cast<float>(isPeriodic(kind) ? MaximumPoints : MaximumPoints - 1);
                }
            }
            for (const float x : places) {
                points.push_back({x, mix(a.valueAt(kind, x), b.valueAt(kind, x))});
            }
        }
        result.setPoints(kind, std::move(points));
    }
    return result;
}

QJsonObject GradeCurves::toJson() const {
    QJsonObject object;
    for (int i = 0; i < GradeCurveKinds; ++i) {
        const auto kind = static_cast<GradeCurveKind>(i);
        if (points(kind) == neutralPoints(kind)) {
            continue;
        }
        QJsonArray points;
        for (const Point& point : this->points(kind)) {
            points.append(QJsonArray{static_cast<double>(point.x), static_cast<double>(point.y)});
        }
        object.insert(QLatin1String(Ids[static_cast<std::size_t>(i)]), points);
    }
    return object;
}

GradeCurves GradeCurves::fromJson(const QJsonObject& object) {
    GradeCurves curves;
    for (int i = 0; i < GradeCurveKinds; ++i) {
        const QJsonValue value = object.value(QLatin1String(Ids[static_cast<std::size_t>(i)]));
        if (!value.isArray()) {
            continue;
        }
        Points points;
        for (const QJsonValue& entry : value.toArray()) {
            const QJsonArray point = entry.toArray();
            points.push_back({static_cast<float>(point.at(0).toDouble()), static_cast<float>(point.at(1).toDouble())});
        }
        curves.setPoints(static_cast<GradeCurveKind>(i), std::move(points));
    }
    return curves;
}
