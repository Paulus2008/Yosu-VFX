#include "FlowNoise.h"

#include <algorithm>
#include <cmath>

namespace {

std::uint32_t scramble(std::uint32_t v) {
    const std::uint32_t state = v * 747796405U + 2891336453U;
    const std::uint32_t word = ((state >> ((state >> 28U) + 4U)) ^ state) * 277803737U;
    return (word >> 22U) ^ word;
}

float noiseOf(const Vec3& p, std::uint32_t channel) {
    const std::int32_t cell[3] = {static_cast<std::int32_t>(std::floor(p.x)), static_cast<std::int32_t>(std::floor(p.y)), static_cast<std::int32_t>(std::floor(p.z))};
    const float t[3] = {p.x - static_cast<float>(cell[0]), p.y - static_cast<float>(cell[1]), p.z - static_cast<float>(cell[2])};
    float s[3];
    for (int axis = 0; axis < 3; ++axis) {
        s[axis] = t[axis] * t[axis] * t[axis] * (t[axis] * (t[axis] * 6.0F - 15.0F) + 10.0F);
    }
    const std::uint32_t base = scramble(channel);
    float corner[8];
    for (int i = 0; i < 8; ++i) {
        const int o[3] = {i & 1, (i >> 1) & 1, i >> 2};
        const std::uint32_t h = scramble(static_cast<std::uint32_t>(cell[0] + o[0]) +
                                         scramble(static_cast<std::uint32_t>(cell[1] + o[1]) + scramble(static_cast<std::uint32_t>(cell[2] + o[2]) + base)));
        float sum = 0.0F;
        for (int axis = 0; axis < 3; ++axis) {
            sum += (static_cast<float>((h >> (10 * axis)) & 1023U) / 511.5F - 1.0F) * (t[axis] - static_cast<float>(o[axis]));
        }
        corner[i] = sum;
    }
    const auto mix = [](float a, float b, float share) { return a + (b - a) * share; };
    return mix(mix(mix(corner[0], corner[1], s[0]), mix(corner[2], corner[3], s[0]), s[1]),
               mix(mix(corner[4], corner[5], s[0]), mix(corner[6], corner[7], s[0]), s[1]), s[2]);
}

} // namespace

float turningNoise(const Vec3& p, float time, std::uint32_t channel) {
    const float step = std::floor(time);
    float t = time - step;
    t = t * t * (3.0F - 2.0F * t);
    const std::uint32_t at = static_cast<std::uint32_t>(static_cast<std::int32_t>(step)) * 3U + channel;
    const float a = noiseOf(p, at);
    return a + (noiseOf(p, at + 3U) - a) * t;
}

namespace {
Vec3 potentialOf(const Vec3& p, float time) {
    return {turningNoise(p, time, 0U), turningNoise(p + Vec3{37.7F, 37.7F, 37.7F}, time, 1U), turningNoise(p - Vec3{71.3F, 71.3F, 71.3F}, time, 2U)};
}
} // namespace

Vec3 curlNoise(const Vec3& p, float time) {
    constexpr float H = 0.05F;
    const Vec3 dx = potentialOf(p + Vec3{H, 0.0F, 0.0F}, time) - potentialOf(p - Vec3{H, 0.0F, 0.0F}, time);
    const Vec3 dy = potentialOf(p + Vec3{0.0F, H, 0.0F}, time) - potentialOf(p - Vec3{0.0F, H, 0.0F}, time);
    const Vec3 dz = potentialOf(p + Vec3{0.0F, 0.0F, H}, time) - potentialOf(p - Vec3{0.0F, 0.0F, H}, time);
    return Vec3{dy.z - dz.y, dz.x - dx.z, dx.y - dy.x} * (1.0F / (2.0F * H));
}

Vec3 turbulenceAt(const Vec3& point, float frequency, float time, int octaves) {
    Vec3 sum;
    float share = 1.0F;
    float total = 0.0F;
    for (int i = 0; i < octaves; ++i) {
        sum = sum + curlNoise(point * frequency, time) * share;
        total += share;
        frequency *= 2.0F;
        time *= 1.5F;
        share *= 0.5F;
    }
    return sum * (1.0F / std::max(total, 1e-6F));
}
