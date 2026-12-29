#include "PaintKernel.h"

#include "MergeKernel.h"
#include "backend/Effects/Roto/PaintProgram.h"

#include <cmath>

namespace EffectKernels {

namespace {

// The picture at a place between pixels, times alpha; nothing outside.
Pixel sampled(const Frame& frame, float x, float y) {
    const float left = std::floor(x - 0.5F);
    const float top = std::floor(y - 0.5F);
    const float fx = x - 0.5F - left;
    const float fy = y - 0.5F - top;
    Pixel sum{};
    for (int dy = 0; dy < 2; ++dy) {
        for (int dx = 0; dx < 2; ++dx) {
            const Pixel texel = premultiply(frame.fetchBorder(static_cast<int>(left) + dx, static_cast<int>(top) + dy));
            const float weight = (dx ? fx : 1.0F - fx) * (dy ? fy : 1.0F - fy);
            for (std::size_t c = 0; c < 4; ++c) {
                sum[c] += texel[c] * weight;
            }
        }
    }
    return sum;
}

} // namespace

Pixel paint(const std::vector<float>& p, const Frame& source, const Frame& painting, int x, int y) {
    using namespace PaintProgram;
    const auto w = static_cast<float>(painting.width());
    const auto h = static_cast<float>(painting.height());
    const float px = static_cast<float>(x) + 0.5F;
    const float py = static_cast<float>(y) + 0.5F;
    const Pixel& before = painting.fetch(x, y);
    const int column = static_cast<int>(std::floor((px / w - p[3]) / p[5] * p[1]));
    const int row = static_cast<int>(std::floor((py / h - p[4]) / p[6] * p[2]));
    if (column < 0 || row < 0 || column >= static_cast<int>(p[1]) || row >= static_cast<int>(p[2])) {
        return before;
    }
    const float* cell = &p[static_cast<std::size_t>(p[7]) + static_cast<std::size_t>(row * static_cast<int>(p[1]) + column) * 2];
    Pixel result = premultiply(before);
    bool painted = false;
    const auto finish = [&](int index, float cover) {
        const float* s = &p[Header + static_cast<std::size_t>(index) * StrokeFloats];
        cover *= s[Opacity];
        if (cover <= 0.0F) {
            return;
        }
        painted = true;
        const int from = static_cast<int>(s[Source]);
        Pixel top{s[Red], s[Red + 1], s[Red + 2], 1.0F};
        if (from > 0) {
            const Frame& picture = from == 1 ? source : painting;
            if (s[Elsewhere] < 0.5F) {
                top = premultiply(picture.fetch(x, y));
            } else {
                const float* m = s + Matrix;
                const float u = px / h;
                const float v = py / h;
                top = sampled(picture, (m[0] * u + m[1] * v + m[2]) * h, (m[3] * u + m[4] * v + m[5]) * h);
            }
        }
        const int mode = static_cast<int>(s[Blend]);
        if (from > 0 && mode == 0) {
            // A copy takes the alpha along: what was painted there goes.
            for (std::size_t c = 0; c < 4; ++c) {
                // Exact where all is covered and where both are equal.
                result[c] = cover >= 1.0F ? top[c] : result[c] + (top[c] - result[c]) * cover;
            }
            return;
        }
        for (float& value : top) {
            value *= cover;
        }
        result = mergePremultiplied(mode, false, top, result);
    };
    int stroke = -1;
    float cover = 0.0F;
    for (std::size_t i = 0; i < static_cast<std::size_t>(cell[1]); ++i) {
        const float* piece = &p[static_cast<std::size_t>(p[static_cast<std::size_t>(cell[0]) + i])];
        if (const int next = static_cast<int>(piece[0]); next != stroke) {
            if (stroke >= 0) {
                finish(stroke, cover);
            }
            stroke = next;
            cover = 0.0F;
        }
        const float* s = &p[Header + static_cast<std::size_t>(stroke) * StrokeFloats];
        const float* v = &p[static_cast<std::size_t>(piece[1])];
        for (int e = 0; e < static_cast<int>(piece[2]); ++e, v += 3) {
            const float ax = v[0] * w;
            const float ay = v[1] * h;
            const float ex = v[3] * w - ax;
            const float ey = v[4] * h - ay;
            const float t = std::clamp(((px - ax) * ex + (py - ay) * ey) / std::max(ex * ex + ey * ey, 1e-12F), 0.0F, 1.0F);
            const float dx = px - ax - ex * t;
            const float dy = py - ay - ey * t;
            const float radius = s[Radius] * h * (v[2] + (v[5] - v[2]) * t);
            const float soft = std::max(radius * (1.0F - s[Hardness]), 1.0F);
            const float ramp = std::clamp((radius + 0.5F - std::sqrt(dx * dx + dy * dy)) / soft, 0.0F, 1.0F);
            cover = std::max(cover, ramp * ramp * (3.0F - 2.0F * ramp) * std::min(2.0F * radius, 1.0F));
        }
    }
    if (stroke >= 0) {
        finish(stroke, cover);
    }
    return painted ? unpremultiply(result) : before;
}

} // namespace EffectKernels
