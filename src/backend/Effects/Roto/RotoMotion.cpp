#include "RotoMotion.h"

#include <cmath>

namespace {

using Vertex = BezierPath::Vertex;

// Behind the camera nothing has a place: it stays.
Vertex mapped(const std::optional<MotionMatrix>& motion, const Vertex& p, double aspect) {
    if (!motion) {
        return p;
    }
    const auto there = motion->map((static_cast<double>(p[0]) - 0.5) * aspect, static_cast<double>(p[1]) - 0.5);
    return there ? Vertex{static_cast<float>(there->first / aspect + 0.5), static_cast<float>(there->second + 0.5)} : p;
}

template <typename Map>
BezierPoint pointThrough(const BezierPoint& p, Map&& map) {
    BezierPoint result = p;
    const Vertex at = map(Vertex{p.x, p.y});
    const Vertex in = map(Vertex{p.x + p.inX, p.y + p.inY});
    const Vertex out = map(Vertex{p.x + p.outX, p.y + p.outY});
    result.x = at[0];
    result.y = at[1];
    result.inX = in[0] - at[0];
    result.inY = in[1] - at[1];
    result.outX = out[0] - at[0];
    result.outY = out[1] - at[1];
    return result;
}

} // namespace

Vertex RotoMotion::moved(const Vertex& p, float t) const {
    const Vertex now = mapped(around[1], p, aspect);
    if (t == 0.0F) {
        return now;
    }
    const Vertex before = mapped(around[0], p, aspect);
    const Vertex after = mapped(around[2], p, aspect);
    Vertex result{};
    for (std::size_t i = 0; i < 2; ++i) {
        const float slope = 0.5F * (after[i] - before[i]);
        const float bend = 0.5F * (after[i] + before[i]) - now[i];
        result[i] = now[i] + t * (slope + t * bend);
    }
    return result;
}

Vertex RotoMotion::back(const Vertex& p) const {
    return around[1] ? mapped(around[1]->inverse(), p, aspect) : p;
}

float RotoMotion::scaleAt(const Vertex& p) const {
    if (!around[1]) {
        return 1.0F;
    }
    constexpr float Step = 1e-3F; // of the height
    const auto a = static_cast<float>(aspect);
    const Vertex at = moved(p);
    const Vertex x = moved(Vertex{p[0] + Step / a, p[1]});
    const Vertex y = moved(Vertex{p[0], p[1] + Step});
    const float area = (x[0] - at[0]) * a * (y[1] - at[1]) - (x[1] - at[1]) * (y[0] - at[0]) * a;
    return std::sqrt(std::abs(area)) / Step;
}

BezierPoint RotoMotion::moved(const BezierPoint& p, float t) const {
    return pointThrough(p, [&](const Vertex& v) { return moved(v, t); });
}

BezierPoint RotoMotion::back(const BezierPoint& p) const {
    return pointThrough(p, [&](const Vertex& v) { return back(v); });
}
