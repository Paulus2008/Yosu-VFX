#pragma once

#include "GraphBuild.h"

namespace fxtest {

// The usual order: plate, key with its three mattes, refined, unmixed,
// despilled, over a new background with the additive detail.
inline EffectStack fullKey() {
    constexpr int In = EffectStack::MediaIn;
    constexpr int Out = EffectStack::MediaOut;
    EffectStack stack;
    const int plate = add(stack, "key.plate", {{"blur", 3.0F}});
    const int key = add(stack, "key.ibk");
    const int garbage = add(stack, "mask.rectangle", {{"width", 0.8F}, {"height", 0.9F}, {"invert", 1.0F}});
    const int core = add(stack, "mask.ellipse", {{"width", 0.2F}, {"height", 0.3F}});
    const int refine = add(stack, "key.refine", {{"radius", 14.0F}});
    const int unmix = add(stack, "key.unmix");
    const int despill = add(stack, "key.despill", {{"algorithm", 5.0F}});
    const int back = add(stack, "composite.background");
    stack.setValues(stack.indexOfNode(back), {0.1F, 0.2F, 0.5F, 1.0F});
    const int additive = add(stack, "key.additive");
    const int merge = add(stack, "composite.merge");
    wire(stack, In, plate);
    wire(stack, In, key);
    wire(stack, plate, key, EffectPorts::Second);
    wire(stack, garbage, key, EffectPorts::Garbage);
    wire(stack, core, key, EffectPorts::Core);
    wire(stack, core, key, EffectPorts::Holdout);
    wire(stack, key, refine);
    wire(stack, refine, unmix);
    wire(stack, plate, unmix, EffectPorts::Second);
    wire(stack, unmix, despill);
    wire(stack, back, additive);
    wire(stack, In, additive, EffectPorts::Second);
    wire(stack, plate, additive, EffectPorts::Plate);
    wire(stack, additive, merge);
    wire(stack, despill, merge, EffectPorts::Second);
    wire(stack, merge, Out);
    return stack;
}

} // namespace fxtest
