#pragma once

#include "backend/Effects/Stack/EffectChain.h"

// Before/after comparison of the clip grades in the viewer (Color page).
// It only changes how the viewer runs the grade stage of each clip
// (TimelineComposer::composeForViewer); the project and the export always
// use the grade as it is.
struct GradeCompare {
    enum class Mode {
        Graded,   // the grade as it is
        Original, // the grade skipped (before)
        Split     // graded left of `split`, original right of it
    };

    Mode mode = Mode::Graded;
    // Split: share of the picture width, from the left, that shows the grade.
    float split = 0.5F;

    // The grade stage as the viewer runs it. Split keeps the stage's input
    // (Push), grades it, and mixes both with a rectangle mask (MaskShape,
    // MaskMix); a light line of a few px marks the border. An empty grade stays
    // empty in every mode (no pass).
    EffectChain stage(const EffectChain& grade) const;

    bool operator==(const GradeCompare& other) const {
        return mode == other.mode && split == other.split;
    }
    bool operator!=(const GradeCompare& other) const { return !(*this == other); }
};
