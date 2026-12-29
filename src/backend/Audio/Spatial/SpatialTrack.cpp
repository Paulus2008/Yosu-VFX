#include "SpatialTrack.h"

#include <algorithm>
#include <cmath>

SpatialPosition SpatialPosition::fromValues(const std::array<float, Values>& values) noexcept {
    return {values[0], values[1], values[2], values[3]};
}

SpatialPosition SpatialPosition::stereoHalf(float side) const noexcept {
    constexpr float Near = 0.3F;
    const float apart = side * radius / std::max(Near, std::hypot(x, y));
    return SpatialPosition{x + y * apart, y - x * apart, z, 0.0F}.clamped();
}

float SpatialPosition::distanceGain() const noexcept {
    return 1.0F / std::max(NearestLevel, std::sqrt(x * x + y * y + z * z));
}

SpatialPosition SpatialPosition::clamped() const noexcept {
    return {std::clamp(x, -1.0F, 1.0F), std::clamp(y, -1.0F, 1.0F), std::clamp(z, 0.0F, 1.0F),
            std::clamp(radius, 0.0F, 1.0F)};
}
