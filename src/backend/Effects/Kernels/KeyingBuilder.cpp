#include "KeyingBuilder.h"

#include <algorithm>
#include <cmath>

namespace KeyingBuilder {

namespace {

constexpr int MaximumLevels = 14;
constexpr float LargestWindow = 4.0F; // GuidedSolve, GuidedMean

// The holes (alpha < 1) of the current picture filled from its known pixels.
bool appendFill(EffectChain& chain, int levels) {
    bool added = true;
    for (int i = 0; i < levels; ++i) {
        chain.append({EffectKernel::Push, {}});
        added = added && chain.append({EffectKernel::FillDown, {0.0F}});
    }
    for (int i = 0; i < levels; ++i) {
        added = added && chain.append({EffectKernel::FillUp, {}});
    }
    return added;
}

} // namespace

int levelsFor(float radius) {
    return std::clamp(static_cast<int>(std::ceil(std::log2(std::max(radius, 1.0F)))) + 1, 1, MaximumLevels);
}

bool appendCleanPlate(EffectChain* chain, const PlateSettings& settings, const QSize& size) {
    EffectChain plate = *chain;
    plate.append({EffectKernel::Push, {}});
    bool added = plate.append({EffectKernel::ScreenMatte,
                               {static_cast<float>(settings.screen), settings.threshold, settings.softness}});
    if (settings.erode > 0.0F) {
        added = added && plate.append({EffectKernel::Morphology, {-settings.erode, 0.0F}}) &&
                plate.append({EffectKernel::Morphology, {-settings.erode, 1.0F}});
    }
    added = added && plate.append({EffectKernel::MaskApply, {}});
    if (settings.grain > 0.0F) {
        plate.append({EffectKernel::Push, {}}); // the known pixels, for PlateGrain
    }
    if (settings.temporal) {
        added = added && plate.appendPlate(settings.temporal->request, settings.temporal->frame,
                                           settings.temporal->fit);
    }
    added = added &&
            appendFill(plate, size.isEmpty()
                                  ? MaximumLevels - 1
                                  : levelsFor(static_cast<float>(std::max(size.width(), size.height())))) &&
            plate.appendGaussian(settings.blur) &&
            (settings.grain <= 0.0F || plate.append({EffectKernel::PlateGrain, {settings.grain}}));
    if (added) {
        *chain = std::move(plate);
    }
    return added;
}

bool appendEdgeExtend(EffectChain* chain, float solid, float radius, float amount) {
    const float high = std::clamp(solid, 0.01F, 1.0F);
    const float low = high * 0.9F;
    EffectChain extended = *chain;
    extended.append({EffectKernel::Push, {}});
    if (!extended.append({EffectKernel::MatteLevels, {low, high}}) ||
        !appendFill(extended, levelsFor(radius)) ||
        !extended.append({EffectKernel::EdgeExtend, {low, high, amount}})) {
        return false;
    }
    *chain = std::move(extended);
    return true;
}

bool appendRefine(EffectChain* chain, const RefineSettings& settings) {
    EffectChain refined = *chain;
    bool added = true;
    refined.append({EffectKernel::Push, {}});
    const bool trimap = settings.band >= 1.0F;
    if (trimap) {
        added = refined.append({EffectKernel::MatteRange, {settings.band, 0.0F}}) &&
                refined.append({EffectKernel::MatteRange, {settings.band, 1.0F}});
        refined.append({EffectKernel::Push, {}});
        refined.recall(1);
    } else {
        refined.append({EffectKernel::Push, {}});
    }
    // Wide windows on a smaller level: the models vary slowly, the detail
    // comes from the full-size picture in GuidedApply.
    float radius = std::max(settings.radius, 1.0F);
    float scale = 1.0F;
    while (radius > LargestWindow) {
        added = added && refined.append({EffectKernel::FillDown, {1.0F}});
        radius *= 0.5F;
        scale *= 2.0F;
    }
    added = added &&
            refined.append({EffectKernel::GuidedSolve, {std::max(radius, 1.0F), settings.detail * settings.detail}}) &&
            refined.append({EffectKernel::GuidedMean, {std::max(radius, 1.0F)}}) &&
            refined.append({EffectKernel::GuidedApply, {trimap ? 1.0F : 0.0F, settings.strength, scale}});
    if (added) {
        *chain = std::move(refined);
    }
    return added;
}

} // namespace KeyingBuilder
