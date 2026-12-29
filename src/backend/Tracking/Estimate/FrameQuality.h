#pragma once

#include "LumaImage.h"

#include <array>
#include <vector>

// Measurements of one analysis picture that tell whether its motion can be
// trusted: brightness, detail (mean gradient: drops under motion blur and
// in flat or dark frames) and a luma histogram (a scene cut changes it).
// Only the pixels with weight > 0 count (analysis region and mask).
struct FrameQuality {
    static constexpr int Bins = 32;

    float meanLuma = 0.0F;
    float detail = 0.0F; // mean gradient magnitude, luma per pixel
    std::array<float, Bins> histogram{}; // normalised, sums to 1

    static FrameQuality measure(const LumaImage& image, const std::vector<float>& weights);
};

// 0 (same distribution) .. 1 (disjoint): Hellinger distance of the
// histograms.
float histogramDistance(const FrameQuality& a, const FrameQuality& b);
