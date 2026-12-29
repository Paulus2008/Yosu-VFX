#pragma once

#include "KernelFrame.h"

// CPU reference of Shaders/Effects/warp.glsl and of the kernel Shuffle.
// Parameters: Warp/WarpProgram.h.
namespace EffectKernels {

Pixel lensDistorted(const std::vector<float>& p, const Frame& frame, int x, int y);
Pixel gridWarped(const std::vector<float>& p, const Frame& frame, int x, int y);
// `level`: the current picture, `full`: the held one; the output has its size.
Pixel cornerPinned(const std::vector<float>& p, const Frame& level, const Frame& full, int x, int y);
// `map`: the current picture, `picture`: the held one.
Pixel displaced(const std::vector<float>& p, const Frame& map, const Frame& picture, int x, int y);
// Every output channel is one of: r g b a of the current picture (0 .. 3), r g
// b a of the held one (4 .. 7), 0 (8), 1 (9).
Pixel shuffled(const std::vector<float>& p, const Pixel& current, const Pixel& held);

} // namespace EffectKernels
