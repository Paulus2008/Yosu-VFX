#pragma once

#include "LayerLook.h"

// One picture of a FrameComposition in its stages, run in this order:
//
//   effects (VFX, the clip's graph) -> grade (Color page) -> fades (edit)
//   -> crop and opacity (LayerLook), all on the whole picture; then placed on
//      the canvas
//
// The grade sits on top of the VFX and below the edit's fades, so a lift
// never raises a fade's black. An inactive grade is an empty chain: no
// pass, no extra image. chain() is what the GPU and the CPU reference run.
struct CompositionLayer {
    EffectChain effects;
    EffectChain grade;
    EffectChain fades;
    LayerLook look;

    bool isEmpty() const noexcept {
        return effects.isEmpty() && grade.isEmpty() && fades.isEmpty() && look.isNeutral();
    }
    EffectChain chain() const;

    bool operator==(const CompositionLayer& other) const {
        return effects == other.effects && grade == other.grade && fades == other.fades &&
               look == other.look;
    }
    bool operator!=(const CompositionLayer& other) const { return !(*this == other); }
};
