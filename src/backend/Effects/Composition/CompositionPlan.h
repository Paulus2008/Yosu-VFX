#pragma once

#include "CompositionProgram.h"

#include <array>
#include <cstdint>
#include <vector>

// How a CompositionProgram runs within a memory budget: which image holds
// which value and when, and which part of the picture each dispatch writes.
//
// Without need for tiles every value has the size of its picture, one
// dispatch per step. When the images would exceed the budget, the picture
// is computed in tiles: a tile's images only cover the tile and what the
// neighbourhood kernels after it read around it (the halo, followed back
// through every step, so the result is the same to the bit).
//
// Kernels with a wide reach (glow pyramids, blurs, transforms) would make
// halos as large as the picture and every tile compute everything again.
// The steps are therefore cut into stages: a stage runs tile by tile, the
// few values that later stages read are kept whole.
struct CompositionPlan {
    struct Dispatch {
        int step = 0;
        PixelRegion target; // pixels to write, in the picture's coordinates
        // Position of the images' first pixel in the picture.
        std::array<int, 2> targetOrigin{0, 0};
        std::array<std::array<int, 2>, CompositionProgram::MaximumInputs> inputOrigins{};
    };

    std::vector<Dispatch> dispatches; // in order
    std::vector<int> images;          // image of each value, -1 for inputs and unused values
    std::vector<QSize> imageSizes;
    int columns = 1;
    int rows = 1;
    int stages = 1;
    std::uint64_t bytes = 0; // of all images

    bool isTiled() const noexcept { return columns * rows > 1; }

    // The coarsest grid whose images take at most `budget` bytes, with little
    // extra work if possible, else with wider halos instead of kept values;
    // if none fits, the plan with the smallest images.
    static CompositionPlan create(const CompositionProgram& program, int bytesPerPixel, std::uint64_t budget);
};
