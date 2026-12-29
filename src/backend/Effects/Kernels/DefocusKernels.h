#pragma once

#include "KernelFrame.h"

// CPU reference of Shaders/Effects/defocus.glsl (Defocus/DefocusProgram.h).
namespace EffectKernels {

Pixel defocusCoc(const std::vector<float>& p, const Pixel& depth);
Pixel defocusPack(const Frame& coc, int x, int y);
Pixel defocusLevels(const std::vector<float>& p, const Frame& pack, const Frame& picture, int x, int y);
Pixel defocusGather(const std::vector<float>& p, const Frame& picture, const Frame& pack, const Frame& levels, int x, int y);

} // namespace EffectKernels
