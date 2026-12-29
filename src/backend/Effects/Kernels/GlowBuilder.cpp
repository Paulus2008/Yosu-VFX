#include "GlowBuilder.h"

#include "backend/Effects/Stack/MathCurve.h"

#include <algorithm>
#include <cmath>
#include <numeric>

namespace GlowBuilder {

namespace {

// Radius (3 sigma) of the first level; level i reaches twice as far as i - 1.
constexpr float FirstLevelRadius = 1.8F;
constexpr int MaximumLevels = 12;

std::array<float, 3> weights(GlowSettings::Measure measure) {
    return measure == GlowSettings::Measure::AcesCg
               ? std::array<float, 3>{0.2722287F, 0.6740818F, 0.0536895F}
               : std::array<float, 3>{0.2126F, 0.7152F, 0.0722F};
}

bool appendPyramid(EffectChain& chain, const GlowSettings& settings) {
    const std::vector<float> levels = levelWeights(settings);
    // Down: every finer level stays held (the first Push is full size and
    // gives the last GlowUp its target).
    for (std::size_t i = 0; i < levels.size(); ++i) {
        chain.append({EffectKernel::Push, {}});
        chain.append({EffectKernel::GlowDown, {}});
    }
    // Up: the coarser sum enlarged onto the next finer level.
    float carried = levels.back();
    for (std::size_t i = levels.size(); i-- > 0;) {
        if (!chain.append({EffectKernel::GlowUp, {i > 0 ? levels[i - 1] : 0.0F, carried}})) {
            return false;
        }
        carried = 1.0F;
    }
    return true;
}

} // namespace

std::vector<float> levelWeights(const GlowSettings& settings) {
    const float span = std::max(1.0F, std::log2(std::max(settings.radius, 0.0F) / FirstLevelRadius));
    const int count = std::clamp(static_cast<int>(std::ceil(span)), 1, MaximumLevels);
    const float k = std::max(settings.falloff, 1e-3F);
    std::vector<float> result;
    for (int i = 0; i < count; ++i) {
        const float t = 1.0F - static_cast<float>(i) / span;
        const float value = settings.falloffCurve.empty()
                                ? std::expm1(k * t) / std::expm1(k)
                                : MathCurve::evaluate(settings.falloffCurve.data(), t);
        result.push_back(std::max(value, 0.0F));
    }
    const float sum = std::accumulate(result.begin(), result.end(), 0.0F);
    if (sum <= 0.0F) {
        // The curve is 0 everywhere: only the innermost level is left.
        std::fill(result.begin(), result.end(), 0.0F);
        result.front() = 1.0F;
        return result;
    }
    for (float& value : result) {
        value /= sum;
    }
    return result;
}

bool append(EffectChain* chain, const GlowSettings& settings, const EffectChain* mask) {
    if (settings.intensity <= 0.0F && !settings.glowOnly) {
        return true; // no light added: the picture stays as it is
    }
    // A rejected pass must not leave a dangling hold: built in a copy.
    EffectChain glow = *chain;
    const std::array<float, 3> luma = weights(settings.measure);
    EffectPass extract{EffectKernel::GlowExtract,
                       {settings.threshold, settings.knee,
                        settings.measure == GlowSettings::Measure::MaxChannel ? 0.0F : 1.0F, luma[0],
                        luma[1], luma[2]}};
    const std::vector<float> none{0.0F, 1.0F, 0.0F};
    const std::vector<float>& knee = settings.kneeCurve.empty() ? none : settings.kneeCurve;
    extract.parameters.insert(extract.parameters.end(), knee.begin(), knee.end());
    if (!glow.append(std::move(extract))) {
        return false;
    }
    if (mask) {
        glow.append({EffectKernel::Push, {}});
        glow.appendChain(*mask);
        glow.append({EffectKernel::MaskApply, {}});
    }
    // Anamorphic: squeeze, spread evenly, stretch back. The spread is then
    // elliptical while the light stays where it is.
    const double aspect = std::clamp(static_cast<double>(settings.aspect), 0.125, 8.0);
    const double sx = aspect > 1.0 ? 1.0 / aspect : 1.0;
    const double sy = aspect < 1.0 ? aspect : 1.0;
    const bool pyramid = settings.spread == GlowSettings::Spread::MultiLevel;
    if (settings.radius >= 1.0F || pyramid) {
        const bool spread =
            glow.appendTransform(MotionMatrix::scaling(sx, sy), 0, 0) &&
            (pyramid ? appendPyramid(glow, settings)
                     : glow.appendGaussian(settings.radius, settings.borderBlack)) &&
            glow.appendTransform(MotionMatrix::scaling(1.0 / sx, 1.0 / sy), 0, 0);
        if (!spread) {
            return false;
        }
    }
    if (settings.aberration > 0.0F) {
        glow.append({EffectKernel::GlowAberration, {settings.aberration}});
    }
    if (!glow.append({EffectKernel::GlowComposite,
                      {settings.intensity, settings.tint[0], settings.tint[1], settings.tint[2],
                       static_cast<float>(settings.maskMode), settings.maskInfluence,
                       settings.glowOnly ? 1.0F : 0.0F}})) {
        return false;
    }
    *chain = std::move(glow);
    return true;
}

} // namespace GlowBuilder
