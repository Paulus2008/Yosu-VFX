#include "GlowKernels.h"

#include "backend/Effects/Stack/MathCurve.h"

#include <cmath>

namespace EffectKernels {

// With t = position within the soft knee (0..1), the classic quadratic knee
// is knee * t * t; a curve f replaces one of the two t: knee * t * f(t).
// Above the knee the light is brightness - threshold, scaled by f(1).
Pixel glowExtract(const std::vector<float>& p, const Pixel& texel) {
    const float threshold = std::max(p[0], 0.0F);
    const float knee = std::max(threshold * std::clamp(p[1], 0.0F, 1.0F), 1e-5F);
    const float r = std::max(texel[0], 0.0F);
    const float g = std::max(texel[1], 0.0F);
    const float b = std::max(texel[2], 0.0F);
    const float brightness =
        p[2] > 0.5F ? r * p[3] + g * p[4] + b * p[5] : std::max({r, g, b});
    float light = 0.0F;
    if (p[6] >= 1.0F) {
        const float t = std::clamp((brightness - threshold + knee) / (2.0F * knee), 0.0F, 1.0F);
        light = std::max(MathCurve::evaluate(&p[6], t), 0.0F) *
                std::max(knee * t, brightness - threshold);
    } else {
        float soft = std::clamp(brightness - threshold + knee, 0.0F, 2.0F * knee);
        soft = soft * soft / (4.0F * knee);
        light = std::max(soft, brightness - threshold);
    }
    const float contribution = light / std::max(brightness, 1e-5F);
    return {r * contribution, g * contribution, b * contribution, texel[3]};
}

// Premultiplied add; the light also covers transparent areas (coverage =
// brightest light channel, at most 1).
Pixel glowComposite(const std::vector<float>& p, const Pixel& glow, const Pixel& original) {
    const int maskMode = static_cast<int>(p[4] + 0.5F);
    float mask = 1.0F;
    if (maskMode == 1) {
        mask = original[3];
    } else if (maskMode == 2) {
        mask = 1.0F - original[3];
    }
    const float factor = 1.0F - std::clamp(p[5], 0.0F, 1.0F) * (1.0F - mask);
    const float scale = glow[3] * p[0] * factor;
    float light[3];
    for (std::size_t c = 0; c < 3; ++c) {
        light[c] = std::max(glow[c], 0.0F) * scale * p[1 + c];
    }
    const float coverage = std::clamp(std::max({light[0], light[1], light[2]}), 0.0F, 1.0F);
    const bool glowOnly = p[6] > 0.5F;
    const float base = glowOnly ? 0.0F : original[3];
    const float alpha = base + (1.0F - base) * coverage;
    Pixel result{};
    for (std::size_t c = 0; c < 3; ++c) {
        const float sum = original[c] * base + light[c];
        result[c] = alpha > 0.0F ? sum / alpha : 0.0F;
    }
    result[3] = alpha;
    return result;
}

Pixel glowDown(const Frame& source, int x, int y) {
    static constexpr float Weights[4] = {0.125F, 0.375F, 0.375F, 0.125F};
    Pixel sum{};
    for (int j = 0; j < 4; ++j) {
        for (int i = 0; i < 4; ++i) {
            const Pixel t = premultiply(source.fetchBorder(2 * x - 1 + i, 2 * y - 1 + j));
            const float weight = Weights[i] * Weights[j];
            for (std::size_t c = 0; c < 4; ++c) {
                sum[c] += t[c] * weight;
            }
        }
    }
    return unpremultiply(sum);
}

Pixel glowUp(const std::vector<float>& p, const Frame& coarse, const Frame& fine, int x, int y) {
    // The pixel's centre in index space of the coarse level (half the size).
    const float px = (static_cast<float>(x) + 0.5F) * 0.5F - 0.5F;
    const float py = (static_cast<float>(y) + 0.5F) * 0.5F - 0.5F;
    const float cx = std::floor(px + 0.5F);
    const float cy = std::floor(py + 0.5F);
    const auto spline = [](float d, float* w) {
        w[0] = 0.5F * (0.5F - d) * (0.5F - d);
        w[1] = 0.75F - d * d;
        w[2] = 0.5F * (0.5F + d) * (0.5F + d);
    };
    float wx[3];
    float wy[3];
    spline(px - cx, wx);
    spline(py - cy, wy);
    Pixel sum{};
    for (int j = 0; j < 3; ++j) {
        for (int i = 0; i < 3; ++i) {
            const Pixel t = premultiply(coarse.fetchBorder(static_cast<int>(cx) - 1 + i,
                                                           static_cast<int>(cy) - 1 + j));
            const float weight = wx[i] * wy[j] * p[1];
            for (std::size_t c = 0; c < 4; ++c) {
                sum[c] += t[c] * weight;
            }
        }
    }
    const Pixel level = premultiply(fine.fetch(x, y));
    for (std::size_t c = 0; c < 4; ++c) {
        sum[c] += level[c] * p[0];
    }
    return unpremultiply(sum);
}

Pixel glowAberration(const std::vector<float>& p, const Frame& source, int x, int y) {
    const float cx = 0.5F * static_cast<float>(source.width());
    const float cy = 0.5F * static_cast<float>(source.height());
    const auto sample = [&](float scale) {
        const float ix = (static_cast<float>(x) + 0.5F - cx) * scale + cx - 0.5F;
        const float iy = (static_cast<float>(y) + 0.5F - cy) * scale + cy - 0.5F;
        const float fx = std::floor(ix);
        const float fy = std::floor(iy);
        const int x0 = static_cast<int>(fx);
        const int y0 = static_cast<int>(fy);
        const float tx = ix - fx;
        const float ty = iy - fy;
        const Pixel a = premultiply(source.fetch(x0, y0));
        const Pixel b = premultiply(source.fetch(x0 + 1, y0));
        const Pixel c = premultiply(source.fetch(x0, y0 + 1));
        const Pixel d = premultiply(source.fetch(x0 + 1, y0 + 1));
        Pixel out{};
        for (std::size_t k = 0; k < 4; ++k) {
            const float top = a[k] + (b[k] - a[k]) * tx;
            const float bottom = c[k] + (d[k] - c[k]) * tx;
            out[k] = top + (bottom - top) * ty;
        }
        return out;
    };
    const Pixel red = sample(1.0F - p[0]);
    const Pixel green = premultiply(source.fetch(x, y));
    const Pixel blue = sample(1.0F + p[0]);
    return unpremultiply({red[0], green[1], blue[2], std::max({red[3], green[3], blue[3]})});
}

} // namespace EffectKernels
