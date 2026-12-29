#include "KeyingKernels.h"

#include <cmath>
#include <cstdint>

namespace EffectKernels {

namespace {

constexpr float Tiny = 1e-5F;

float unit(float t) { return std::clamp(t, 0.0F, 1.0F); }

float smoothUnit(float t) {
    t = unit(t);
    return t * t * (3.0F - 2.0F * t);
}

float luma(const Pixel& c) { return 0.2126F * c[0] + 0.7152F * c[1] + 0.0722F * c[2]; }

// Channels of a screen colour (0 green, 1 blue, 2 red): its own, the others.
struct Screen {
    std::size_t key;
    std::size_t first;
    std::size_t second;
};
Screen screenOf(float index) {
    static constexpr Screen Screens[] = {{1, 0, 2}, {2, 0, 1}, {0, 1, 2}};
    return Screens[std::clamp(static_cast<int>(index + 0.5F), 0, 2)];
}

// How much more of the screen colour than of the others, scaled by its
// brightness: independent of an uneven lighting.
Pixel screenMatte(const std::vector<float>& p, const Pixel& c) {
    const Screen s = screenOf(p[0]);
    const float excess = (c[s.key] - std::max(c[s.first], c[s.second])) / std::max(c[s.key], 1e-4F);
    const float m = smoothUnit((excess - p[1]) / std::max(p[2], 1e-3F)) * unit(c[3]);
    return {m, m, m, m};
}

float levels(float value, float low, float high) { return unit((value - low) / std::max(high - low, 1e-4F)); }

Pixel imageKey(const std::vector<float>& p, const Pixel& plate, const Pixel& picture) {
    const Screen s = screenOf(p[0]);
    const auto difference = [&](const Pixel& c) { return c[s.key] - (c[s.first] * p[1] + c[s.second] * p[2]); };
    const float full = difference(plate);
    const float alpha = plate[3] > 0.0F && full > Tiny ? 1.0F - unit(difference(picture) / full) : 1.0F;
    return {picture[0], picture[1], picture[2], levels(alpha, p[3], p[4]) * picture[3]};
}

Pixel fillDown(const std::vector<float>& p, const Frame& source, int x, int y) {
    const bool plain = p[0] > 0.5F;
    Pixel sum{};
    for (int j = 0; j < 2; ++j) {
        for (int i = 0; i < 2; ++i) {
            const Pixel texel = plain ? source.fetch(2 * x + i, 2 * y + j)
                                      : premultiply(source.fetchBorder(2 * x + i, 2 * y + j));
            for (std::size_t c = 0; c < 4; ++c) {
                sum[c] += texel[c] * (plain ? 0.25F : 1.0F);
            }
        }
    }
    if (plain) {
        return sum;
    }
    Pixel result = unpremultiply(sum);
    result[3] = std::min(sum[3], 1.0F);
    return result;
}

// Bilinear sample of a half-size level at the position of a full-size one.
template <typename Fetch> Pixel bilinear(float px, float py, const Fetch& fetch) {
    const float fx = std::floor(px);
    const float fy = std::floor(py);
    const float wx = px - fx;
    const float wy = py - fy;
    Pixel sum{};
    for (int j = 0; j < 2; ++j) {
        for (int i = 0; i < 2; ++i) {
            const float w = (i == 1 ? wx : 1.0F - wx) * (j == 1 ? wy : 1.0F - wy);
            const Pixel texel = fetch(static_cast<int>(fx) + i, static_cast<int>(fy) + j);
            for (std::size_t c = 0; c < 4; ++c) {
                sum[c] += texel[c] * w;
            }
        }
    }
    return sum;
}

Pixel fillUp(const Frame& coarse, const Frame& fine, int x, int y) {
    const Pixel below = bilinear((static_cast<float>(x) + 0.5F) * 0.5F - 0.5F,
                                 (static_cast<float>(y) + 0.5F) * 0.5F - 0.5F,
                                 [&](int i, int j) { return premultiply(coarse.fetch(i, j)); });
    const Pixel known = fine.fetch(x, y);
    const float weight = unit(known[3]);
    Pixel sum{};
    for (std::size_t c = 0; c < 3; ++c) {
        sum[c] = known[c] * weight + below[c] * (1.0F - weight);
    }
    sum[3] = weight + below[3] * (1.0F - weight);
    return unpremultiply(sum);
}

Pixel edgeExtend(const std::vector<float>& p, const Pixel& fill, const Pixel& picture) {
    const float w = (1.0F - levels(picture[3], p[0], p[1])) * p[2] * unit(fill[3]);
    Pixel result = picture;
    for (std::size_t c = 0; c < 3; ++c) {
        result[c] += (fill[c] - picture[c]) * w;
    }
    return result;
}

Pixel unmix(const std::vector<float>& p, const Pixel& plate, const Pixel& extended, const Pixel& keyed) {
    const float alpha = unit(keyed[3]);
    const int method = static_cast<int>(p[1] + 0.5F);
    float trust = method == 1 ? 1.0F : method == 2 ? 0.0F : smoothUnit(alpha / std::max(p[0], 1e-3F));
    if (alpha <= Tiny || plate[3] <= 0.0F) {
        trust = 0.0F;
    }
    Pixel result = keyed;
    if (alpha >= 1.0F) {
        return result; // opaque: the picture is the foreground
    }
    for (std::size_t c = 0; c < 3; ++c) {
        const float closed = std::max((keyed[c] - (1.0F - alpha) * plate[c]) / std::max(alpha, Tiny), 0.0F);
        result[c] = extended[c] + (closed - extended[c]) * trust;
    }
    return result;
}

// The local linear model alpha = a . rgb + b of one window (He et al.):
// a = (covariance + eps)^-1 cov(rgb, alpha), solved by the adjugate.
Pixel guidedSolve(const std::vector<float>& p, const Frame& source, int x, int y) {
    const int radius = static_cast<int>(p[0]);
    std::array<float, 3> mean{};
    std::array<float, 3> cross{};
    std::array<float, 6> square{}; // rr rg rb gg gb bb
    float alpha = 0.0F;
    const Pixel origin = source.fetch(x, y);
    for (int j = -radius; j <= radius; ++j) {
        for (int i = -radius; i <= radius; ++i) {
            const Pixel& t = source.fetch(x + i, y + j);
            // Around the centre pixel: small numbers, exact covariances.
            const std::array<float, 3> c{t[0] - origin[0], t[1] - origin[1], t[2] - origin[2]};
            const float a = t[3] - origin[3];
            alpha += a;
            for (std::size_t k = 0; k < 3; ++k) {
                mean[k] += c[k];
                cross[k] += c[k] * a;
            }
            square[0] += c[0] * c[0];
            square[1] += c[0] * c[1];
            square[2] += c[0] * c[2];
            square[3] += c[1] * c[1];
            square[4] += c[1] * c[2];
            square[5] += c[2] * c[2];
        }
    }
    const float n = 1.0F / static_cast<float>((2 * radius + 1) * (2 * radius + 1));
    alpha *= n;
    for (std::size_t k = 0; k < 3; ++k) {
        mean[k] *= n;
        cross[k] = cross[k] * n;
    }
    const float eps = std::max(p[1], 1e-7F);
    const float rr = square[0] * n - mean[0] * mean[0] + eps;
    const float rg = square[1] * n - mean[0] * mean[1];
    const float rb = square[2] * n - mean[0] * mean[2];
    const float gg = square[3] * n - mean[1] * mean[1] + eps;
    const float gb = square[4] * n - mean[1] * mean[2];
    const float bb = square[5] * n - mean[2] * mean[2] + eps;
    const std::array<float, 3> d{cross[0] - mean[0] * alpha, cross[1] - mean[1] * alpha, cross[2] - mean[2] * alpha};
    const float i00 = gg * bb - gb * gb;
    const float i01 = rb * gb - rg * bb;
    const float i02 = rg * gb - rb * gg;
    const float i11 = rr * bb - rb * rb;
    const float i12 = rb * rg - rr * gb;
    const float i22 = rr * gg - rg * rg;
    const float inverse = 1.0F / std::max(rr * i00 + rg * i01 + rb * i02, 1e-24F);
    Pixel result{(i00 * d[0] + i01 * d[1] + i02 * d[2]) * inverse, (i01 * d[0] + i11 * d[1] + i12 * d[2]) * inverse,
                 (i02 * d[0] + i12 * d[1] + i22 * d[2]) * inverse, 0.0F};
    result[3] = origin[3] + alpha;
    for (std::size_t k = 0; k < 3; ++k) {
        result[3] -= result[k] * (origin[k] + mean[k]);
    }
    return result;
}

Pixel guidedMean(const std::vector<float>& p, const Frame& source, int x, int y) {
    const int radius = static_cast<int>(p[0]);
    Pixel sum{};
    for (int j = -radius; j <= radius; ++j) {
        for (int i = -radius; i <= radius; ++i) {
            const Pixel& t = source.fetch(x + i, y + j);
            for (std::size_t c = 0; c < 4; ++c) {
                sum[c] += t[c];
            }
        }
    }
    const float n = 1.0F / static_cast<float>((2 * radius + 1) * (2 * radius + 1));
    for (float& value : sum) {
        value *= n;
    }
    return sum;
}

Pixel guidedApply(const std::vector<float>& p, const KernelInputs& in, int x, int y) {
    const float scale = 1.0F / p[2];
    const Pixel model = bilinear((static_cast<float>(x) + 0.5F) * scale - 0.5F,
                                 (static_cast<float>(y) + 0.5F) * scale - 0.5F,
                                 [&](int i, int j) { return in.current.fetch(i, j); });
    Pixel result = in.third.fetch(x, y);
    float alpha = unit(model[0] * result[0] + model[1] * result[1] + model[2] * result[2] + model[3]);
    if (p[0] > 0.5F) {
        const Pixel range = in.second.fetch(x, y);
        alpha = range[0] >= 0.999F ? 1.0F : range[1] <= 0.001F ? 0.0F : alpha;
    }
    result[3] += (alpha - result[3]) * p[1];
    return result;
}

Pixel matteRange(const std::vector<float>& p, const Frame& source, int x, int y) {
    const int radius = static_cast<int>(p[0]);
    const bool vertical = p[1] > 0.5F;
    float low = 1.0F;
    float high = 0.0F;
    for (int i = -radius; i <= radius; ++i) {
        const Pixel& t = vertical ? source.fetch(x, y + i) : source.fetch(x + i, y);
        low = std::min(low, vertical ? t[0] : unit(t[3]));
        high = std::max(high, vertical ? t[1] : unit(t[3]));
    }
    return {low, high, 0.0F, 1.0F};
}

Pixel despill(const std::vector<float>& p, const Pixel& in) {
    const Screen s = screenOf(p[0]);
    const int algorithm = static_cast<int>(p[1] + 0.5F);
    const float key = in[s.key];
    const float a = in[s.first];
    const float b = in[s.second];
    Pixel out = in;
    if (algorithm == 5) {
        // Hue shift: the excess moves into the neighbour channels, the more
        // into the one the colour already leans to.
        const float excess = std::max(key - std::max(a, b) * p[3], 0.0F) * p[2];
        const float lean = std::clamp((a - b) / std::max(key - std::min(a, b), Tiny), -1.0F, 1.0F);
        out[s.first] = a + excess * (0.5F + 0.5F * lean);
        out[s.second] = b + excess * (0.5F - 0.5F * lean);
        out[s.key] = key + (std::min(key, std::max(out[s.first], out[s.second])) - key) * p[2];
    } else {
        float limit = 0.5F * (a + b);
        if (algorithm == 1) {
            limit = std::max(a, b);
        } else if (algorithm >= 2 && static_cast<std::size_t>(algorithm - 2) != s.key) {
            limit = in[static_cast<std::size_t>(algorithm - 2)];
        }
        out[s.key] = key - std::max(key - limit * p[3], 0.0F) * p[2];
    }
    const float restore = (luma(in) - luma(out)) * p[4];
    for (std::size_t c = 0; c < 3; ++c) {
        out[c] += restore;
    }
    return out;
}

Pixel additiveKey(const std::vector<float>& p, const Pixel& plate, const Pixel& picture, const Pixel& background) {
    if (plate[3] <= 0.0F) {
        return background;
    }
    Pixel light{};
    Pixel shade{};
    for (std::size_t c = 0; c < 3; ++c) {
        const float d = picture[c] - plate[c];
        const float detail = std::max(std::abs(d) - p[2], 0.0F);
        light[c] = d > 0.0F ? detail : 0.0F;
        shade[c] = d < 0.0F ? unit((plate[c] - detail) / std::max(plate[c], Tiny)) : 1.0F;
    }
    const float greyLight = luma(light);
    const float greyShade = luma(shade);
    Pixel result = background;
    for (std::size_t c = 0; c < 3; ++c) {
        const float multiply = greyShade + (shade[c] - greyShade) * p[3];
        const float plus = greyLight + (light[c] - greyLight) * p[3];
        result[c] = background[c] * (1.0F + (multiply - 1.0F) * p[1]) + plus * p[0];
    }
    return result;
}

Pixel matteCombine(const std::vector<float>& p, const Pixel& matte, const Pixel& keyed) {
    const float m = unit(matte[3]);
    Pixel result = keyed;
    switch (static_cast<MatteInput>(static_cast<int>(p[0] + 0.5F))) {
    case MatteInput::Core:
    case MatteInput::Holdout: result[3] = std::max(keyed[3], m); break;
    case MatteInput::Garbage: result[3] = keyed[3] * (1.0F - m); break;
    case MatteInput::Replace: result[3] = m; break;
    case MatteInput::Model: result[3] = matte[3] > 0.0F ? unit(matte[0]) : keyed[3]; break;
    }
    if (p[1] > 0.5F) {
        result[0] = result[1] = result[2] = result[3];
    }
    return result;
}

float excessOf(const Screen& s, const Pixel& c) {
    return (c[s.key] - std::max(c[s.first], c[s.second])) / std::max(c[s.key], 1e-4F);
}

Pixel plateJoin(const std::vector<float>& p, const Pixel& plate, const Pixel& known) {
    const Screen s = screenOf(p[0]);
    const float cleaner = (excessOf(s, plate) - excessOf(s, known)) / std::max(p[1], 1e-3F) - 1.0F;
    const float other = unit(plate[3]);
    const float own = unit(known[3]) * (1.0F - (other > 0.0F ? smoothUnit(cleaner) : 0.0F));
    const float alpha = own + other * (1.0F - own);
    Pixel result{0.0F, 0.0F, 0.0F, alpha};
    if (alpha > 0.0F) {
        for (std::size_t c = 0; c < 3; ++c) {
            result[c] = (known[c] * own + plate[c] * other * (1.0F - own)) / alpha;
        }
    }
    return result;
}

std::uint32_t hash(std::uint32_t state) { // PCG, as in the shader
    const std::uint32_t value = state * 747796405U + 2891336453U;
    const std::uint32_t word = ((value >> ((value >> 28U) + 4U)) ^ value) * 277803737U;
    return (word >> 22U) ^ word;
}

Pixel plateGrain(const std::vector<float>& p, const Pixel& plate, const Frame& known, int x, int y) {
    constexpr int Tile = 32;
    constexpr std::uint32_t Tries = 16;
    Pixel result = plate;
    const float missing = p[0] * (1.0F - unit(known.fetch(x, y)[3]));
    const int spanX = known.width() - Tile - 2;
    const int spanY = known.height() - Tile - 2;
    if (missing <= 0.0F || spanX <= 0 || spanY <= 0) {
        return result;
    }
    // Every tile copies a piece of screen from one place: the grain keeps its size.
    const std::uint32_t tile = static_cast<std::uint32_t>(x / Tile) * 73856093U ^
                               static_cast<std::uint32_t>(y / Tile) * 19349663U;
    for (std::uint32_t i = 0; i < Tries; ++i) {
        const std::uint32_t place = hash(tile ^ (i + 1U) * 83492791U);
        const int sx = 1 + static_cast<int>((place & 0xFFFFU) % static_cast<std::uint32_t>(spanX)) + x % Tile;
        const int sy = 1 + static_cast<int>((place >> 16U) % static_cast<std::uint32_t>(spanY)) + y % Tile;
        Pixel mean{};
        float solid = 1.0F;
        for (int j = -1; j <= 1; ++j) {
            for (int k = -1; k <= 1; ++k) {
                const Pixel& t = known.fetch(sx + k, sy + j);
                solid = std::min(solid, t[3]);
                for (std::size_t c = 0; c < 3; ++c) {
                    mean[c] += t[c] * (1.0F / 9.0F);
                }
            }
        }
        if (solid >= 0.999F) {
            const Pixel& t = known.fetch(sx, sy);
            for (std::size_t c = 0; c < 3; ++c) {
                // 3 / sqrt(8): what the mean takes out of white noise.
                result[c] += (t[c] - mean[c]) * 1.0606602F * missing;
            }
            break;
        }
    }
    return result;
}

} // namespace

Pixel keying(EffectKernel kernel, const std::vector<float>& p, const KernelInputs& in, int x, int y) {
    switch (kernel) {
    case EffectKernel::ScreenMatte: return screenMatte(p, in.current.fetch(x, y));
    case EffectKernel::MatteLevels: {
        Pixel result = in.current.fetch(x, y);
        result[3] = levels(result[3], p[0], p[1]);
        return result;
    }
    case EffectKernel::ImageKey: return imageKey(p, in.current.fetch(x, y), in.second.fetch(x, y));
    case EffectKernel::FillDown: return fillDown(p, in.current, x, y);
    case EffectKernel::FillUp: return fillUp(in.current, in.second, x, y);
    case EffectKernel::EdgeExtend: return edgeExtend(p, in.current.fetch(x, y), in.second.fetch(x, y));
    case EffectKernel::Unmix:
        return unmix(p, in.second.fetch(x, y), in.current.fetch(x, y), in.third.fetch(x, y));
    case EffectKernel::GuidedSolve: return guidedSolve(p, in.current, x, y);
    case EffectKernel::GuidedMean: return guidedMean(p, in.current, x, y);
    case EffectKernel::GuidedApply: return guidedApply(p, in, x, y);
    case EffectKernel::MatteRange: return matteRange(p, in.current, x, y);
    case EffectKernel::Despill: return despill(p, in.current.fetch(x, y));
    case EffectKernel::AdditiveKey:
        return additiveKey(p, in.current.fetch(x, y), in.second.fetch(x, y), in.third.fetch(x, y));
    case EffectKernel::Premultiply:
        return p[0] > 0.5F ? unpremultiply(in.current.fetch(x, y)) : premultiply(in.current.fetch(x, y));
    case EffectKernel::MatteCombine: return matteCombine(p, in.current.fetch(x, y), in.second.fetch(x, y));
    case EffectKernel::PlateJoin: return plateJoin(p, in.current.fetch(x, y), in.second.fetch(x, y));
    case EffectKernel::PlateGrain: return plateGrain(p, in.current.fetch(x, y), in.second, x, y);
    default: return in.current.fetch(x, y);
    }
}

Pixel lightWrap(const std::vector<float>& p, const Pixel& blurred, const Pixel& behind, const Pixel& picture) {
    // Half of what a straight edge blurs away lies behind it: all light there, none inside.
    const float edge = std::clamp(2.0F * (1.0F - blurred[3]), 0.0F, 1.0F) * p[0];
    const float brightness = luma(behind) * behind[3];
    const float share = p[1] <= 0.0F ? 1.0F : brightness > p[1] ? (brightness - p[1]) / brightness : 0.0F;
    Pixel result = picture;
    for (std::size_t c = 0; c < 3; ++c) {
        const float light = std::max(behind[c] * behind[3], 0.0F) * share * edge;
        const float room = p[2] > 0.5F ? 1.0F - std::clamp(picture[c], 0.0F, 1.0F) : 1.0F;
        result[c] += light * room;
    }
    return result;
}

Pixel edgeMix(const std::vector<float>& p, const Pixel& blurred, const Pixel& picture) {
    const float a = std::clamp(blurred[3], 0.0F, 1.0F);
    const float share = std::clamp(4.0F * a * (1.0F - a), 0.0F, 1.0F) * p[0];
    const Pixel from = premultiply(picture);
    const Pixel to = premultiply(blurred);
    Pixel sum{};
    for (std::size_t c = 0; c < 4; ++c) {
        sum[c] = from[c] + (to[c] - from[c]) * share;
    }
    return unpremultiply(sum);
}

} // namespace EffectKernels
