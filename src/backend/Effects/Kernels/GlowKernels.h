#pragma once

#include "KernelFrame.h"

// CPU reference of Shaders/Effects/glow.glsl.
namespace EffectKernels {

// Kernel GlowExtract: the light above the threshold. Parameters: threshold,
// knee (share of the threshold), measure (0 brightest channel, 1 weighted
// luminance), weights r g b, then the knee curve (MathCurve program).
Pixel glowExtract(const std::vector<float>& p, const Pixel& texel);

// Kernel GlowComposite: the light (current) added to the original (held).
Pixel glowComposite(const std::vector<float>& p, const Pixel& glow, const Pixel& original);

// Kernel GlowDown: the next pyramid level, half the size (rounded up):
// binomial 4 x 4, transparent black outside.
Pixel glowDown(const Frame& source, int x, int y);

// Kernel GlowUp: `fine` (held) * p[0] + `coarse` (current) enlarged to its
// size with a quadratic B-spline * p[1], transparent black outside.
Pixel glowUp(const std::vector<float>& p, const Frame& coarse, const Frame& fine, int x, int y);

// Kernel GlowAberration: red enlarged and blue shrunk about the centre by
// p[0] (bilinear, transparent outside).
Pixel glowAberration(const std::vector<float>& p, const Frame& source, int x, int y);

} // namespace EffectKernels
