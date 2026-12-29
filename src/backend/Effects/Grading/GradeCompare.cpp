#include "GradeCompare.h"

#include <algorithm>

namespace {

// The border line: a soft column this many px wide at any resolution.
constexpr float LineFeather = 3.0F;
constexpr float LineOpacity = 0.9F;

// MaskShape: an upright rectangle over the full height (layout in
// EffectChain.h); `feather` in px.
EffectPass columnMask(float left, float right, float feather) {
    const float width = std::max(right - left, 0.0F);
    return {EffectKernel::MaskShape,
            {0.0F, (left + right) * 0.5F, 0.5F, width, 2.0F, 1.0F, 0.0F, feather, 0.0F, 1.0F, 0.0F,
             0.0F, 1.0F, 0.0F}}; // no falloff program: smoothstep
}

} // namespace

EffectChain GradeCompare::stage(const EffectChain& grade) const {
    if (grade.isEmpty() || mode == Mode::Graded) {
        return grade;
    }
    if (mode == Mode::Original) {
        return {};
    }
    const float border = std::clamp(split, 0.0F, 1.0F);
    EffectChain chain;
    chain.append({EffectKernel::Push, {}}); // the original
    chain.appendStage(grade);
    chain.append({EffectKernel::Push, {}}); // the graded picture
    chain.append(columnMask(0.0F, border, 0.0F));
    chain.append({EffectKernel::MaskMix, {}});
    // The border: a light overlay inside a thin soft column.
    chain.append({EffectKernel::Push, {}});
    chain.append({EffectKernel::Overlay, {1.0F, 1.0F, 1.0F, LineOpacity, 0.0F}});
    chain.append({EffectKernel::Push, {}});
    chain.append(columnMask(border, border, LineFeather));
    chain.append({EffectKernel::MaskMix, {}});
    return chain;
}
