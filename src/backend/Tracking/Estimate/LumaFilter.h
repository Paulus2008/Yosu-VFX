#pragma once

#include "LumaImage.h"

// What the planar tracker compares instead of the brightness itself.
enum class LumaFilter : int {
    None = 0,
    HighPass = 1,     // without the slow changes of the light
    LocalContrast = 2 // mean 0 and spread 1 around every pixel: comparing such
                      // pictures is a ZNCC in every window, so shadows, flicker
                      // and gradients of the light drop out
};

namespace LumaFilters {

// In place. The grain is smoothed a little first, and where there is nothing
// but grain it is not blown up to detail.
void apply(LumaFilter filter, LumaImage* image);

// Standard deviation of the grain (Immerkaer).
float grainOf(const LumaImage& image);

} // namespace LumaFilters
