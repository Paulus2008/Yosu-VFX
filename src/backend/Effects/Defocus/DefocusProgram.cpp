#include "DefocusProgram.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace DefocusProgram {

namespace {

constexpr double Pi = 3.14159265358979323846;

// Area of an aperture of `blades` over that of the circle around it.
double shareOf(int blades, double curvature) {
    if (blades < 3) {
        return 1.0;
    }
    constexpr int Steps = 256;
    const double wedge = 2.0 * Pi / blades;
    double sum = 0.0;
    for (int i = 0; i < Steps; ++i) {
        const double angle = ((i + 0.5) / Steps - 0.5) * wedge;
        const double straight = std::cos(0.5 * wedge) / std::cos(angle);
        const double edge = straight + (1.0 - straight) * curvature;
        sum += edge * edge;
    }
    return sum / Steps;
}

} // namespace

std::vector<float> coc(const Settings& s) {
    return {static_cast<float>(s.depth), static_cast<float>(s.channel), s.nearest, s.farthest, s.focus, 0.5F * std::max(s.zone, 0.0F),
            std::max(s.infinity, 0.0F), std::clamp(s.maximum, 0.0F, MaximumRadius)};
}

std::vector<float> levels(const Settings& s) { return {s.gain, s.threshold}; }

std::vector<float> gather(const Settings& s) {
    const double angle = s.rotation * Pi / 180.0;
    const float squeeze = std::clamp(s.squeeze, 0.25F, 4.0F);
    const int blades = s.blades < 3 ? 0 : std::min(s.blades, 16);
    return {s.gain, s.threshold, std::clamp(s.maximum, 0.0F, MaximumRadius), static_cast<float>(blades),
            std::clamp(s.curvature, 0.0F, 1.0F), static_cast<float>(std::cos(angle)), static_cast<float>(std::sin(angle)), squeeze,
            std::clamp(s.catsEye, 0.0F, 1.0F), static_cast<float>(shareOf(blades, s.curvature) / squeeze), 0.0F, 0.0F, 1.0F, 1.0F};
}

float distanceOf(float value, Depth depth, float nearest, float farthest) {
    constexpr float None = std::numeric_limits<float>::infinity();
    if (!std::isfinite(value)) {
        return None;
    }
    const float z = depth == Depth::Inverse ? (value > 0.0F ? 1.0F / value : None)
                    : depth == Depth::Normalized ? nearest + value * (farthest - nearest) : value;
    return z > 0.0F ? z : None;
}

Atlas::Atlas(const QSize& picture)
    : width(picture.width()), height(picture.height()), column(2 * divided(picture.width(), 4)) {
    int row = 0;
    for (int level = 1; level <= Levels; ++level) {
        top[static_cast<std::size_t>(level)] = row;
        row += divided(height, 1 << level);
    }
    top[0] = row; // rows in use
}

QSize Atlas::size() const { return {std::max(width, 2 * column), std::max(height, top[0])}; }

} // namespace DefocusProgram
