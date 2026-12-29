#pragma once

#include "KernelFrame.h"

#include "backend/Effects/Stack/EffectChain.h"

// CPU reference of the keying kernels (Shaders/Effects/keying.glsl): screen
// matte, image-based key, push-pull fill, unmixing, guided matte, despill,
// additive key, alpha state and matte inputs.
namespace EffectKernels {

// The inputs of one pass: the current picture and the held ones (`second` =
// top of the stack, `third` below it; the current one where a kernel reads
// fewer).
struct KernelInputs {
    const Frame& current;
    const Frame& second;
    const Frame& third;
};

// One output pixel of a keying kernel (isKeyingKernel).
Pixel keying(EffectKernel kernel, const std::vector<float>& p, const KernelInputs& in, int x, int y);

// What makes a cut-out sit in its background (kernels LightWrap, EdgeMix).
Pixel lightWrap(const std::vector<float>& p, const Pixel& blurred, const Pixel& behind, const Pixel& picture);
Pixel edgeMix(const std::vector<float>& p, const Pixel& blurred, const Pixel& picture);

} // namespace EffectKernels
