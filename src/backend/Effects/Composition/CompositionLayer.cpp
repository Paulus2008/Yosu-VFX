#include "CompositionLayer.h"

EffectChain CompositionLayer::chain() const {
    if (grade.isEmpty() && fades.isEmpty() && !look.isMasked()) {
        return effects;
    }
    // The effects come first, so their media slots stay as they are.
    EffectChain result = effects;
    result.appendStage(grade);
    result.appendStage(fades);
    look.appendMask(&result);
    return result;
}
