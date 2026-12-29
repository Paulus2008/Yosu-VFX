#pragma once

#include "backend/Effects/Stack/EffectStack.h"
#include "WorkingEffectOps.h"

#include <array>

// The primary grade of the Color page: exposure, lift, ASC CDL (slope /
// offset / power), contrast around a pivot, saturation and a highlight
// roll-off (soft clip), in this order. It is the catalog effect
// "color.correction"; this struct is its typed view for the Color page
// (GradeStage) and the tests.
struct ColorCorrection {
    static QString effectId() { return QStringLiteral("color.correction"); }

    float exposureStops = 0.0F;
    float contrast = 1.0F;
    // Mid grey of a scene-linear working space.
    float pivot = 0.18F;
    float saturation = 1.0F;
    std::array<float, 3> slope{1.0F, 1.0F, 1.0F};
    std::array<float, 3> offset{0.0F, 0.0F, 0.0F};
    std::array<float, 3> power{1.0F, 1.0F, 1.0F};
    // Lift of the shadows towards 1: rgb * (1 - lift) + lift, before the
    // CDL; 1.0 stays 1.0, 0.0 becomes lift.
    std::array<float, 3> lift{0.0F, 0.0F, 0.0F};
    // Highlight roll-off, last: 0 = off; otherwise channels above
    // clipLevel * (1 - softClip) bend smoothly towards clipLevel and never
    // pass it (WorkingEffectOp::Type::SoftClip).
    float softClip = 0.0F;
    float clipLevel = 1.0F;

    bool isIdentity() const;
    // Per-pixel ops of the grade; identity steps are left out.
    WorkingEffectOps ops() const;

    // Values in the catalog parameter order. Later parameters were
    // appended: projects with 13 values (before lift) or 16 values (before
    // the soft clip) read the missing ones as neutral.
    std::vector<float> values() const;
    static ColorCorrection fromValues(const std::vector<float>& values);
    EffectInstance toInstance() const { return {effectId(), values(), true}; }

    bool operator==(const ColorCorrection& other) const { return values() == other.values(); }
    bool operator!=(const ColorCorrection& other) const { return !(*this == other); }
};
