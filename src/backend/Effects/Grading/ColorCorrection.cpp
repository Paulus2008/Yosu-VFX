#include "ColorCorrection.h"

#include "backend/Effects/Catalog/Library/EffectLibrary.h"

namespace {

constexpr std::size_t ValueCount = 18;

} // namespace

bool ColorCorrection::isIdentity() const {
    return *this == ColorCorrection{};
}

WorkingEffectOps ColorCorrection::ops() const {
    WorkingEffectOps result;
    if (exposureStops != 0.0F) {
        result.append(WorkingEffectOps::exposure(exposureStops));
    }
    const std::array<float, 3> one{1.0F, 1.0F, 1.0F};
    const std::array<float, 3> zero{0.0F, 0.0F, 0.0F};
    if (lift != zero) {
        // A CDL with power 1: rgb * (1 - lift) + lift.
        result.append(WorkingEffectOps::cdl(
            {1.0F - lift[0], 1.0F - lift[1], 1.0F - lift[2]}, lift, one));
    }
    if (slope != one || offset != zero || power != one) {
        result.append(WorkingEffectOps::cdl(slope, offset, power));
    }
    if (contrast != 1.0F) {
        result.append(WorkingEffectOps::contrast(contrast, pivot));
    }
    if (saturation != 1.0F) {
        result.append(WorkingEffectOps::saturation(saturation, EffectLibrary::Rec709Luma));
    }
    if (softClip > 0.0F) {
        result.append(WorkingEffectOps::softClip(softClip, clipLevel));
    }
    return result;
}

std::vector<float> ColorCorrection::values() const {
    return {exposureStops, contrast, pivot, saturation,
            slope[0], slope[1], slope[2],
            offset[0], offset[1], offset[2],
            power[0], power[1], power[2],
            lift[0], lift[1], lift[2],
            softClip, clipLevel};
}

ColorCorrection ColorCorrection::fromValues(const std::vector<float>& values) {
    ColorCorrection result;
    const EffectDefinition* definition = EffectCatalog::instance().find(effectId());
    const std::vector<float> v = definition ? definition->normalizedValues(values) : values;
    if (v.size() < ValueCount) {
        return result;
    }
    result.exposureStops = v[0];
    result.contrast = v[1];
    result.pivot = v[2];
    result.saturation = v[3];
    for (std::size_t channel = 0; channel < 3; ++channel) {
        result.slope[channel] = v[4 + channel];
        result.offset[channel] = v[7 + channel];
        result.power[channel] = v[10 + channel];
        result.lift[channel] = v[13 + channel];
    }
    result.softClip = v[16];
    result.clipLevel = v[17];
    return result;
}
