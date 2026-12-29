#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <vector>

// A single-channel float picture (luma, roughly 0..1) for the motion
// analysis. Row major, no padding. Pure C++.
struct LumaImage {
    int width = 0;
    int height = 0;
    std::vector<float> pixels;

    LumaImage() = default;
    LumaImage(int w, int h, float fill = 0.0F)
        : width(w), height(h),
          pixels(static_cast<std::size_t>(std::max(0, w)) * static_cast<std::size_t>(std::max(0, h)),
                 fill) {}

    bool isEmpty() const noexcept { return width <= 0 || height <= 0 || pixels.empty(); }
    float& at(int x, int y) {
        return pixels[static_cast<std::size_t>(y) * static_cast<std::size_t>(width) +
                      static_cast<std::size_t>(x)];
    }
    float at(int x, int y) const {
        return pixels[static_cast<std::size_t>(y) * static_cast<std::size_t>(width) +
                      static_cast<std::size_t>(x)];
    }
    // Clamp to edge.
    float clamped(int x, int y) const {
        return at(std::clamp(x, 0, width - 1), std::clamp(y, 0, height - 1));
    }
    // Bilinear at a continuous position in pixel-index space (pixel (i, j)
    // sits at (i, j)), clamped to the edge.
    float sample(float x, float y) const {
        const float fx = std::floor(x);
        const float fy = std::floor(y);
        const int x0 = static_cast<int>(fx);
        const int y0 = static_cast<int>(fy);
        const float ax = x - fx;
        const float ay = y - fy;
        if (x0 >= 0 && y0 >= 0 && x0 + 1 < width && y0 + 1 < height) {
            const float* row0 = &pixels[static_cast<std::size_t>(y0) * static_cast<std::size_t>(width) +
                                        static_cast<std::size_t>(x0)];
            const float* row1 = row0 + width;
            const float top = row0[0] + (row0[1] - row0[0]) * ax;
            const float bottom = row1[0] + (row1[1] - row1[0]) * ax;
            return top + (bottom - top) * ay;
        }
        const float top = clamped(x0, y0) + (clamped(x0 + 1, y0) - clamped(x0, y0)) * ax;
        const float bottom =
            clamped(x0, y0 + 1) + (clamped(x0 + 1, y0 + 1) - clamped(x0, y0 + 1)) * ax;
        return top + (bottom - top) * ay;
    }
};
