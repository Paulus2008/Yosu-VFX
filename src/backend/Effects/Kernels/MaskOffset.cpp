#include "MaskOffset.h"

#include "MaskKernels.h"

#include "backend/Effects/Stack/EffectChain.h"

#include <cmath>

namespace MaskOffset {

bool append(EffectChain* chain, float offset, float softness) {
    offset = std::clamp(offset, -Maximum, Maximum);
    softness = std::clamp(softness, 0.0F, 2.0F * Maximum);
    if (offset == 0.0F && softness == 0.0F) {
        return true;
    }
    const float reach = std::abs(offset) + 0.5F * softness + 2.0F;
    bool added = chain->append({EffectKernel::Push, {}}) && chain->append({EffectKernel::DistanceSeed, {}});
    int step = 1;
    while (static_cast<float>(2 * step) < reach) {
        step *= 2;
    }
    for (; step > 0; step /= 2) {
        added = added && chain->append({EffectKernel::DistanceFlood, {static_cast<float>(step)}});
    }
    // Near the edge the pieces have to meet; far from it points would do, and short
    // ones do not stick out at corners.
    const float closest = std::max(std::abs(offset) - 0.5F * softness, 0.0F);
    const float piece = 1.4F / (1.0F + closest / 8.0F);
    return added && chain->append({EffectKernel::DistanceMask, {offset, softness, piece}});
}

} // namespace MaskOffset

namespace EffectKernels {

namespace {

float level(const Frame& mask, int x, int y) {
    return std::clamp(mask.fetch(x, y)[3], 0.0F, 1.0F);
}

} // namespace

Pixel distanceSeed(const Frame& mask, int x, int y) {
    // The crossing nearest to the middle of the cell, and the pixel beside it
    // that is cut more evenly.
    float nearest = 1e30F;
    int gx = 0;
    int gy = 0;
    float ox = 0.0F;
    float oy = 0.0F;
    bool ramp = false; // both sides are cut: the edge is wider than a pixel
    for (int i = 0; i < 4; ++i) {
        const int cx = i & 1;
        const int cy = i >> 1;
        const int px = 2 * x + cx;
        const int py = 2 * y + cy;
        if (px >= mask.width() || py >= mask.height()) {
            continue;
        }
        const float a = level(mask, px, py);
        for (int axis = 0; axis < 2; ++axis) {
            const float b = level(mask, px + 1 - axis, py + axis);
            if ((a >= 0.5F) == (b >= 0.5F)) {
                continue;
            }
            const float t = (0.5F - a) / (b - a);
            const float ax = static_cast<float>(cx) - 0.5F + (axis == 0 ? t : 0.0F);
            const float ay = static_cast<float>(cy) - 0.5F + (axis == 1 ? t : 0.0F);
            if (const float d = ax * ax + ay * ay; d < nearest) {
                nearest = d;
                ox = ax;
                oy = ay;
                gx = px + (axis == 0 && t > 0.5F ? 1 : 0);
                gy = py + (axis == 1 && t > 0.5F ? 1 : 0);
                ramp = std::min(a, b) > 0.0F && std::max(a, b) < 1.0F;
            }
        }
    }
    if (nearest > 1e29F) {
        return {};
    }
    const auto at = [&](int i, int j) { return level(mask, gx + i, gy + j); };
    const float sx = at(1, -1) + 2.0F * at(1, 0) + at(1, 1) - at(-1, -1) - 2.0F * at(-1, 0) - at(-1, 1);
    const float sy = at(-1, 1) + 2.0F * at(0, 1) + at(1, 1) - at(-1, -1) - 2.0F * at(0, -1) - at(1, -1);
    const float slope = std::hypot(sx, sy);
    if (slope < 1e-4F) {
        return {ox, oy, 0.0F, 1.0F};
    }
    const float cut = at(0, 0);
    if (!ramp && cut > 0.0F && cut < 1.0F) {
        // An antialiased edge runs through this pixel as far from its middle as
        // the pixel is covered more than half.
        ox = static_cast<float>(gx - 2 * x) - 0.5F - sx / slope * (cut - 0.5F);
        oy = static_cast<float>(gy - 2 * y) - 0.5F - sy / slope * (cut - 0.5F);
    }
    return {ox, oy, std::atan2(sy, sx), 1.0F};
}

Pixel distanceFlood(const std::vector<float>& p, const Frame& cells, int x, int y) {
    const int step = static_cast<int>(p[0]);
    Pixel best{};
    float nearest = 1e30F;
    for (int j = -1; j <= 1; ++j) {
        for (int i = -1; i <= 1; ++i) {
            const Pixel seed = cells.fetchBorder(x + i * step, y + j * step);
            const float ox = seed[0] + static_cast<float>(2 * i * step);
            const float oy = seed[1] + static_cast<float>(2 * j * step);
            if (seed[3] > 0.5F && ox * ox + oy * oy < nearest) {
                nearest = ox * ox + oy * oy;
                best = {ox, oy, seed[2], 1.0F};
            }
        }
    }
    return best;
}

Pixel distanceMask(const std::vector<float>& p, const Frame& cells, const Frame& mask, int x, int y) {
    float nearest = 1e30F;
    for (int j = -1; j <= 1; ++j) {
        for (int i = -1; i <= 1; ++i) {
            const int cx = x / 2 + i;
            const int cy = y / 2 + j;
            const Pixel seed = cells.fetchBorder(cx, cy);
            if (seed[3] < 0.5F) {
                continue;
            }
            // From the pixel to the middle of the piece, then along it.
            const float ox = static_cast<float>(2 * cx - x) + 0.5F + seed[0];
            const float oy = static_cast<float>(2 * cy - y) + 0.5F + seed[1];
            const float tx = -std::sin(seed[2]);
            const float ty = std::cos(seed[2]);
            const float along = std::clamp(-(ox * tx + oy * ty), -p[2], p[2]);
            const float dx = ox + along * tx;
            const float dy = oy + along * ty;
            nearest = std::min(nearest, dx * dx + dy * dy);
        }
    }
    const float d = std::sqrt(nearest) * (level(mask, x, y) >= 0.5F ? -1.0F : 1.0F);
    const float t = std::clamp(0.5F - (d - p[0]) / std::max(p[1], 1.0F), 0.0F, 1.0F);
    const float m = p[1] > 1.0F ? t * t * (3.0F - 2.0F * t) : t;
    return {m, m, m, m};
}

} // namespace EffectKernels
