#pragma once

#include "KernelFrame.h"

// CPU reference of the mask kernels (working_effects.comp and
// Shaders/Effects/mask_path.glsl, matte.glsl). A mask is (m, m, m, m).
namespace EffectKernels {

// Mask value from a signed distance (px, negative inside): t runs 0 -> 1
// across `feather` px centred on the edge (a step without feather). The
// falloff program at `curve` (MathCurve form) shapes it; without one
// (length 0) smoothstep.
float maskCoverage(float distance, float feather, const float* curve);
Pixel maskValue(float m, float invert, float opacity);

// Kernel MaskShape: 0 rectangle, 1 ellipse (approximate distance), 2 ellipse
// (true distance).
Pixel maskShape(const std::vector<float>& p, int width, int height, int x, int y);
// Signed distance of (x, y) to the ellipse with half axes (a, b), true to
// float precision (fixed-point iteration on the evolute).
float ellipseDistance(float x, float y, float a, float b);

// Kernel MaskSpline: the polygon of the closed Catmull-Rom curve (once per
// pass), then the mask per pixel.
std::vector<std::array<float, 2>> splineVertices(const std::vector<float>& p, int width, int height);
Pixel maskSpline(const std::vector<float>& p, const std::vector<std::array<float, 2>>& vertices,
                 int x, int y);

// Kernel MaskPath: the shapes of a Roto node as polylines (MaskPathProgram.h).
Pixel maskPath(const std::vector<float>& p, int width, int height, int x, int y);

// Kernel MaskMix: the effect's result where the mask is set, its input
// elsewhere (premultiplied).
Pixel maskMix(const Pixel& mask, const Pixel& effected, const Pixel& input);
// Kernel MaskApply: the picture's alpha times the mask.
Pixel maskApply(const Pixel& mask, const Pixel& picture);
Pixel maskInvert(const Pixel& texel);

// Kernel Keyer: a matte from the picture. Parameters: kind (0 luma,
// 1 chroma), r g b (luma weights / key colour), four levels (luma: low, low
// softness, high, high softness; chroma: tolerance, softness), invert.
Pixel keyer(const std::vector<float>& p, const Pixel& texel);
// Kernel Morphology: one axis of an erode (radius < 0) or dilate (> 0) of
// the alpha, `radius` px with fractions; transparent outside.
Pixel morphology(const std::vector<float>& p, const Frame& source, int x, int y);

} // namespace EffectKernels
