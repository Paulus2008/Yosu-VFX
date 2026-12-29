#pragma once

#include "KernelFrame.h"

// CPU reference of Shaders/Effects/paint.glsl (kernel Paint, Roto/PaintProgram.h).
namespace EffectKernels {

// `source`: where strokes take pictures from (current), `painting`: what they
// are painted on (held).
Pixel paint(const std::vector<float>& p, const Frame& source, const Frame& painting, int x, int y);

} // namespace EffectKernels
