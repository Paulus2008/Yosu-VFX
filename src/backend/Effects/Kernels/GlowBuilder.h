#pragma once

#include "backend/Effects/Stack/EffectChain.h"

#include <array>
#include <vector>

// The Glow node as passes. Two spreads:
//   Single       one Gaussian of `radius` px
//   MultiLevel   a pyramid: every level has half the size and twice the
//                reach of the one before. The levels are added with weights
//                w = f(t), t = 1 at the innermost and towards 0 at the
//                outermost one (the convention of a mask's falloff), with
//                f = (e^(k t) - 1) / (e^k - 1), k = `falloff`, or the curve
//                of a Math node.
struct GlowSettings {
    enum class Spread : int { Single = 0, MultiLevel = 1 };
    enum class Measure : int { MaxChannel = 0, Rec709 = 1, AcesCg = 2 };

    float threshold = 0.8F;
    float knee = 0.5F; // share of the threshold
    Measure measure = Measure::MaxChannel;
    Spread spread = Spread::MultiLevel;
    float radius = 25.0F; // px, about 3 sigma of the outermost level
    float falloff = 2.0F;
    float aspect = 1.0F; // > 1 wider, < 1 taller (anamorphic)
    float aberration = 0.0F;
    bool borderBlack = true; // Single: outside the picture is black
    float intensity = 1.0F;
    std::array<float, 3> tint{1.0F, 1.0F, 1.0F};
    int maskMode = 0; // GlowComposite
    float maskInfluence = 1.0F;
    bool glowOnly = false;
    // MathCurve programs, empty = the formulas above / the quadratic knee.
    std::vector<float> falloffCurve;
    std::vector<float> kneeCurve;
};

namespace GlowBuilder {

// Weights of the pyramid levels, innermost (half size) first; they add up
// to 1 and change continuously with the radius.
std::vector<float> levelWeights(const GlowSettings& settings);

// Appends all passes or none. Unbounded: highlights glow in proportion,
// nothing clips at 1. `mask` (optional): the light is masked before it
// spreads.
bool append(EffectChain* chain, const GlowSettings& settings, const EffectChain* mask = nullptr);

} // namespace GlowBuilder
