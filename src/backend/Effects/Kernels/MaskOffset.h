#pragma once

#include "KernelFrame.h"

#include <vector>

class EffectChain;

// Grows or shrinks any mask by a true distance (Shaders/Effects/mask_offset.glsl;
// the CPU reference is below). The edge (alpha 0.5, between the pixels) becomes
// short pieces of line, one per cell of 2 x 2 pixels; jump flooding hands every
// cell its nearest piece, and the last pass measures each pixel against the
// pieces around it. The cost hardly depends on the distance.
//
// Texel of a cell: x, y from its middle to the middle of the piece in pixels, the
// angle of the edge's normal, 1 where there is one.
//
//   DistanceSeed    none; the mask -> cells
//   DistanceFlood   step (cells)
//   DistanceMask    offset px, softness px, half the length of a piece px;
//                   current = cells, held = the mask, which tells inside
//                   from outside
//
// Masks that know their shape take the offset into it instead (MaskShape,
// MaskSpline, MaskPath): no extra pass, and their feather stays.
namespace MaskOffset {

inline constexpr float Maximum = 250.0F; // px, either way

// The current picture's alpha, its edge moved out by `offset` px and spread over
// `softness` px. Nothing is appended for 0 and 0.
bool append(EffectChain* chain, float offset, float softness);

} // namespace MaskOffset

namespace EffectKernels {

Pixel distanceSeed(const Frame& mask, int x, int y);
Pixel distanceFlood(const std::vector<float>& p, const Frame& cells, int x, int y);
Pixel distanceMask(const std::vector<float>& p, const Frame& cells, const Frame& mask, int x, int y);

} // namespace EffectKernels
