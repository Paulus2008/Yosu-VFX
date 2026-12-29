#include "SamplingKernels.h"

#include <cmath>

// Mirrors the sampling functions of Shaders/working_effects.comp line by line.
namespace EffectKernels {

namespace {

// Mirror-repeat index into 0 .. n - 1.
int mirrorIndex(int q, int n) {
    const int period = 2 * n;
    int r = q - period * static_cast<int>(std::floor(static_cast<float>(q) / static_cast<float>(period)));
    if (r < 0) {
        r += period;
    }
    if (r >= period) {
        r -= period;
    }
    return r >= n ? period - 1 - r : r;
}

// A premultiplied texel of `frame` at index (x, y) under the edge mode.
Pixel edgeTexel(const Frame& frame, int x, int y, int edge) {
    const int width = frame.width();
    const int height = frame.height();
    if (edge == 2) {
        x = mirrorIndex(x, width);
        y = mirrorIndex(y, height);
    } else if (edge == 3) {
        x = ((x % width) + width) % width;
        y = ((y % height) + height) % height;
    } else if (edge == 0 && (x < 0 || y < 0 || x >= width || y >= height)) {
        return {0.0F, 0.0F, 0.0F, 0.0F};
    }
    return premultiply(frame.fetch(x, y));
}

// `taps` x `taps` texels around (ix, iy) with these weights.
Pixel weighted(const Frame& frame, int x0, int y0, const float* wx, const float* wy, int taps, int edge) {
    Pixel sum{};
    for (int j = 0; j < taps; ++j) {
        for (int i = 0; i < taps; ++i) {
            const Pixel t = edgeTexel(frame, x0 + i, y0 + j, edge);
            const float weight = wx[i] * wy[j];
            for (std::size_t c = 0; c < 4; ++c) {
                sum[c] += t[c] * weight;
            }
        }
    }
    return sum;
}

// One filtered sample at input index position (ix, iy), premultiplied.
Pixel sampleAt(const Frame& frame, float ix, float iy, int edge, float filter) {
    const float fx = std::floor(ix);
    const float fy = std::floor(iy);
    const int x0 = static_cast<int>(fx);
    const int y0 = static_cast<int>(fy);
    const float tx = ix - fx;
    const float ty = iy - fy;
    if (filter > 0.5F && filter < 1.5F) {
        float wx[4];
        float wy[4];
        catmullRom(tx, wx);
        catmullRom(ty, wy);
        return weighted(frame, x0 - 1, y0 - 1, wx, wy, 4, edge);
    }
    if (filter > 2.5F) {
        float wx[6];
        float wy[6];
        lanczos3(tx, wx);
        lanczos3(ty, wy);
        return weighted(frame, x0 - 2, y0 - 2, wx, wy, 6, edge);
    }
    Pixel sum{};
    const Pixel a = edgeTexel(frame, x0, y0, edge);
    const Pixel b = edgeTexel(frame, x0 + 1, y0, edge);
    const Pixel c = edgeTexel(frame, x0, y0 + 1, edge);
    const Pixel d = edgeTexel(frame, x0 + 1, y0 + 1, edge);
    for (std::size_t k = 0; k < 4; ++k) {
        const float top = a[k] + (b[k] - a[k]) * tx;
        const float bottom = c[k] + (d[k] - c[k]) * tx;
        sum[k] = top + (bottom - top) * ty;
    }
    return sum;
}

// Taps along one footprint axis: 1 up to 1:1, then one per input texel
// covered (at most FootprintTaps; beyond that the box is still averaged,
// just sparser).
int footprintTaps(float texels) {
    return std::clamp(static_cast<int>(std::ceil(texels - 1e-3F)), 1, FootprintTaps);
}

} // namespace

void catmullRom(float t, float* w) {
    w[0] = ((-0.5F * t + 1.0F) * t - 0.5F) * t;
    w[1] = (1.5F * t - 2.5F) * t * t + 1.0F;
    w[2] = ((-1.5F * t + 2.0F) * t + 0.5F) * t;
    w[3] = (0.5F * t - 0.5F) * t * t;
}

void lanczos3(float t, float* w) {
    constexpr float Pi = 3.14159265F;
    float sum = 0.0F;
    for (int i = 0; i < 6; ++i) {
        const float x = (t + 2.0F - static_cast<float>(i)) * Pi;
        w[i] = std::abs(x) < 1e-4F ? 1.0F : 3.0F * std::sin(x) * std::sin(x / 3.0F) / (x * x);
        sum += w[i];
    }
    for (int i = 0; i < 6; ++i) {
        w[i] /= sum;
    }
}

Pixel footprintSum(const Frame& frame, float ix, float iy, float jxx, float jxy, float jyx, float jyy, int edge,
                   float filter) {
    ix = std::clamp(ix, -1.0e6F, 1.0e6F);
    iy = std::clamp(iy, -1.0e6F, 1.0e6F);
    // Filter 2 (primitive, the simplified viewer): one bilinear tap, no
    // footprint average.
    const bool primitive = filter > 1.5F && filter < 2.5F;
    const int nx = primitive ? 1 : footprintTaps(std::sqrt(jxx * jxx + jxy * jxy));
    const int ny = primitive ? 1 : footprintTaps(std::sqrt(jyx * jyx + jyy * jyy));
    Pixel sum{};
    if (nx == 1 && ny == 1) {
        sum = sampleAt(frame, ix, iy, edge, filter); // 1:1 or magnified: one sample
    } else {
        // Minified: a box over the (anisotropic) footprint, bilinear taps
        // (what a mip chain would give, without building one per frame).
        const float weight = 1.0F / static_cast<float>(nx * ny);
        for (int j = 0; j < ny; ++j) {
            const float v = (static_cast<float>(j) + 0.5F) / static_cast<float>(ny) - 0.5F;
            for (int i = 0; i < nx; ++i) {
                const float u = (static_cast<float>(i) + 0.5F) / static_cast<float>(nx) - 0.5F;
                const Pixel t = sampleAt(frame, ix + jxx * u + jyx * v, iy + jxy * u + jyy * v, edge, SampleFilter::Bilinear);
                for (std::size_t c = 0; c < 4; ++c) {
                    sum[c] += t[c] * weight;
                }
            }
        }
    }
    return sum;
}

Pixel footprint(const Frame& frame, float ix, float iy, float jxx, float jxy, float jyx, float jyy, int edge, float filter) {
    Pixel sum = footprintSum(frame, ix, iy, jxx, jxy, jyx, jyy, edge, filter);
    sum[3] = std::clamp(sum[3], 0.0F, 1.0F);
    return unpremultiply(sum);
}

} // namespace EffectKernels
