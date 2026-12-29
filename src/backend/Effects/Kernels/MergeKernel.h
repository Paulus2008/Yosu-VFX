#pragma once

#include "KernelFrame.h"

// CPU reference of Shaders/Effects/merge.glsl (kernel Merge).
namespace EffectKernels {

// Parameters: mode (MergeMode), mix, channel mask (bit 0..3 = R G B A),
// colour math (0 premultiplied, 1 straight), keep RGB where alpha is 0.
// `foreground` = A (current), `background` = B (held), straight alpha.
Pixel merge(const std::vector<float>& p, const Pixel& foreground, const Pixel& background);
// Both and the result times alpha.
Pixel mergePremultiplied(int mode, bool straightMath, const Pixel& foreground, const Pixel& background);

} // namespace EffectKernels
