#pragma once

#include "backend/Effects/Catalog/EffectCatalog.h"

class EffectStack;

// What a grade is computed for: one frame of a clip.
struct GradeFrame {
    EffectContext context;
    // The clip's graph: the trackers its windows follow. Null = none.
    const EffectStack* graph = nullptr;
    // The working space is scene-linear: curves and keys work on ACEScct.
    bool linear = true;
    // The key of this stage as a picture instead of the grade; -1 = the grade.
    int keyOf = -1;
};
