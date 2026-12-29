#include "MergeKernel.h"

#include <cmath>

namespace EffectKernels {

namespace {

float hardLight(float base, float top) {
    return top <= 0.5F ? 2.0F * base * top : 1.0F - 2.0F * (1.0F - base) * (1.0F - top);
}

// W3C soft light; outside 0..1 the background stays (the formula turns
// around there).
float softLight(float base, float top) {
    if (base <= 0.0F || base >= 1.0F) {
        return base;
    }
    if (top <= 0.5F) {
        return base - (1.0F - 2.0F * top) * base * (1.0F - base);
    }
    const float lifted = base <= 0.25F ? ((16.0F * base - 12.0F) * base + 4.0F) * base
                                       : std::sqrt(base);
    return base + (2.0F * top - 1.0F) * (lifted - base);
}

// The separable modes on straight colours: `a` foreground, `b` background.
float blend(int mode, float a, float b) {
    switch (mode) {
    case 2: return a + b;
    case 3: return b - a;
    case 5: return a + b - a * b;
    case 12: return hardLight(a, b);
    case 13: return softLight(b, a);
    case 14: return hardLight(b, a);
    case 15: return std::abs(b) > 1e-6F ? a / b : 0.0F;
    default: return std::sqrt(a * a + b * b);
    }
}

// Modes that work on straight colours: always 12..15, and with the straight
// colour math the ones that differ from premultiplied.
bool blendsStraight(int mode, bool straightMath) {
    return (mode >= 12 && mode <= 15) ||
           (straightMath && (mode == 2 || mode == 3 || mode == 5 || mode == 16));
}

} // namespace

Pixel mergePremultiplied(int mode, bool straightMath, const Pixel& f, const Pixel& b) {
    const float fa = f[3];
    const float ba = b[3];
    const bool straight = blendsStraight(mode, straightMath);
    const Pixel foreground = straight ? unpremultiply(f) : Pixel{};
    const Pixel background = straight ? unpremultiply(b) : Pixel{};
    Pixel r{};
    for (std::size_t c = 0; c < 3; ++c) {
        // W3C compositing form: each layer alone, plus the blend where both are.
        const float rest = b[c] * (1.0F - fa) + f[c] * (1.0F - ba);
        float value = 0.0F;
        if (straight) {
            value = rest + fa * ba * blend(mode, foreground[c], background[c]);
        } else {
            switch (mode) {
            case 1: value = b[c] + f[c] * (1.0F - ba); break;
            case 2: value = f[c] + b[c]; break;
            case 3: value = b[c] - f[c]; break;
            case 4: value = rest + f[c] * b[c]; break;
            case 5: value = f[c] + b[c] - f[c] * b[c]; break;
            case 6: value = rest + std::abs(f[c] * ba - b[c] * fa); break;
            case 7: value = rest + std::max(f[c] * ba, b[c] * fa); break;
            case 8: value = rest + std::min(f[c] * ba, b[c] * fa); break;
            case 9: value = f[c] * ba; break;
            case 10: value = f[c] * (1.0F - ba); break;
            case 11: value = f[c] * ba + b[c] * (1.0F - fa); break;
            case 16: value = std::sqrt(f[c] * f[c] + b[c] * b[c]); break;
            case 17: value = b[c] * fa; break;
            case 18: value = b[c] * (1.0F - fa); break;
            default: value = f[c] + b[c] * (1.0F - fa); break;
            }
        }
        r[c] = value;
    }
    switch (mode) {
    case 9:
    case 17: r[3] = fa * ba; break;
    case 10: r[3] = fa * (1.0F - ba); break;
    case 11: r[3] = ba; break;
    case 18: r[3] = ba * (1.0F - fa); break;
    default: r[3] = fa + ba - fa * ba; break;
    }
    return r;
}

Pixel merge(const std::vector<float>& p, const Pixel& foreground, const Pixel& background) {
    const Pixel b = premultiply(background);
    Pixel r = mergePremultiplied(static_cast<int>(p[0] + 0.5F), p[3] > 0.5F, premultiply(foreground), b);
    const float mix = std::clamp(p[1], 0.0F, 1.0F);
    const int channels = static_cast<int>(p[2] + 0.5F);
    for (std::size_t c = 0; c < 4; ++c) {
        const bool active = ((channels >> c) & 1) != 0;
        r[c] = active ? b[c] * (1.0F - mix) + r[c] * mix : b[c];
    }
    if (r[3] == 0.0F && p[4] > 0.5F) {
        return {background[0], background[1], background[2], 0.0F};
    }
    return unpremultiply(r);
}

} // namespace EffectKernels
