#pragma once

#include "KernelFrame.h"

// Sampling a picture anywhere between its pixels, premultiplied: what every
// kernel that moves pixels shares (CPU reference of working_effects.comp).
namespace EffectKernels {

// How a picture is read (parameter "filter" of the kernels).
namespace SampleFilter {
inline constexpr float Bilinear = 0.0F;
inline constexpr float CatmullRom = 1.0F;
inline constexpr float Primitive = 2.0F; // one bilinear tap: the simplified viewer
inline constexpr float Lanczos3 = 3.0F;
} // namespace SampleFilter

// Weights of Catmull-Rom (4) and Lanczos3 (6, normalised) at fraction `t`.
void catmullRom(float t, float* w);
void lanczos3(float t, float* w);

// Taps along one footprint axis at most (shader: FootprintTaps).
inline constexpr int FootprintTaps = 8;

// The picture around texel index (ix, iy), averaged over the footprint of the
// output pixel (j: texels per pixel step, x across and y down). `edge`: 0
// transparent, 1 clamp, 2 mirror, 3 repeat. Premultiplied, alpha not limited.
Pixel footprintSum(const Frame& frame, float ix, float iy, float jxx, float jxy, float jyx, float jyy, int edge,
                   float filter);
// The same as a finished pixel: straight, alpha 0..1.
Pixel footprint(const Frame& frame, float ix, float iy, float jxx, float jxy, float jyx, float jyy, int edge, float filter);

} // namespace EffectKernels
