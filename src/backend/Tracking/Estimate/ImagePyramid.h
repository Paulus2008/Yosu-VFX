#pragma once

#include "LumaImage.h"

#include <vector>

// Gaussian pyramid of a luma picture plus the gradients of every level
// (Scharr), the input of the pyramidal flow. Level 0 is the picture itself;
// each further level is blurred with the binomial [1 4 6 4 1] / 16 and
// halved. Coarse levels catch large frame-to-frame shifts, fine levels the
// subpixel detail.
class ImagePyramid final {
public:
    ImagePyramid() = default;
    // At most `levels` levels; stops before a level gets smaller than
    // `minimumSize` px on its short side.
    ImagePyramid(const LumaImage& image, int levels, int minimumSize = 24);
    // The same, taking over the picture as level 0 (no copy).
    ImagePyramid(LumaImage&& image, int levels, int minimumSize = 24);

    bool isEmpty() const noexcept { return levels_.empty(); }
    int levelCount() const noexcept { return static_cast<int>(levels_.size()); }
    const LumaImage& level(int index) const { return levels_[static_cast<std::size_t>(index)]; }
    const LumaImage& gradientX(int index) const { return gradX_[static_cast<std::size_t>(index)]; }
    const LumaImage& gradientY(int index) const { return gradY_[static_cast<std::size_t>(index)]; }

    // The halved, blurred picture (one pyramid step).
    static LumaImage downsample(const LumaImage& image);

private:
    std::vector<LumaImage> levels_;
    std::vector<LumaImage> gradX_;
    std::vector<LumaImage> gradY_;
};
