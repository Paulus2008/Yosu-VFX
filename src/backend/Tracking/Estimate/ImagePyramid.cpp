#include "ImagePyramid.h"

#include "backend/Concurrency/Parallel.h"

#include <algorithm>

namespace {

// Scharr derivative (3/10/3), scaled to the intensity change per pixel.
// Rows by pointer; only the first and last column clamp (the interior needs
// no bounds per tap). Same arithmetic as a clamped tap everywhere.
void gradients(const LumaImage& image, LumaImage* gx, LumaImage* gy) {
    *gx = LumaImage(image.width, image.height);
    *gy = LumaImage(image.width, image.height);
    const int w = image.width;
    parallelFor(image.height, [&](int begin, int end) {
        for (int y = begin; y < end; ++y) {
            const float* up = &image.pixels[static_cast<std::size_t>(std::max(0, y - 1)) * static_cast<std::size_t>(w)];
            const float* row = &image.pixels[static_cast<std::size_t>(y) * static_cast<std::size_t>(w)];
            const float* down =
                &image.pixels[static_cast<std::size_t>(std::min(image.height - 1, y + 1)) * static_cast<std::size_t>(w)];
            float* ox = &gx->pixels[static_cast<std::size_t>(y) * static_cast<std::size_t>(w)];
            float* oy = &gy->pixels[static_cast<std::size_t>(y) * static_cast<std::size_t>(w)];
            const auto at = [&](int x) {
                const int l = std::max(0, x - 1);
                const int r = std::min(w - 1, x + 1);
                const float a = up[l], b = up[x], c = up[r];
                const float d = row[l], f = row[r];
                const float g = down[l], h = down[x], i = down[r];
                ox[x] = (3.0F * (c - a) + 10.0F * (f - d) + 3.0F * (i - g)) / 32.0F;
                oy[x] = (3.0F * (g - a) + 10.0F * (h - b) + 3.0F * (i - c)) / 32.0F;
            };
            at(0);
            for (int x = 1; x < w - 1; ++x) {
                const float a = up[x - 1], b = up[x], c = up[x + 1];
                const float d = row[x - 1], f = row[x + 1];
                const float g = down[x - 1], h = down[x], i = down[x + 1];
                ox[x] = (3.0F * (c - a) + 10.0F * (f - d) + 3.0F * (i - g)) / 32.0F;
                oy[x] = (3.0F * (g - a) + 10.0F * (h - b) + 3.0F * (i - c)) / 32.0F;
            }
            if (w > 1) {
                at(w - 1);
            }
        }
    });
}

} // namespace

LumaImage ImagePyramid::downsample(const LumaImage& image) {
    const int width = std::max(1, image.width / 2);
    const int height = std::max(1, image.height / 2);
    const int sw = image.width;
    // Horizontal pass at full height, then vertical while halving; the
    // clamp is only needed where a tap leaves the picture.
    LumaImage horizontal(width, image.height);
    parallelFor(image.height, [&](int begin, int end) {
        for (int y = begin; y < end; ++y) {
            const float* row = &image.pixels[static_cast<std::size_t>(y) * static_cast<std::size_t>(sw)];
            float* out = &horizontal.pixels[static_cast<std::size_t>(y) * static_cast<std::size_t>(width)];
            const auto tap = [&](int x) { return row[std::clamp(x, 0, sw - 1)]; };
            for (int x = 0; x < width; ++x) {
                const int sx = 2 * x;
                if (sx >= 2 && sx + 2 < sw) {
                    out[x] = (row[sx - 2] + 4.0F * row[sx - 1] + 6.0F * row[sx] + 4.0F * row[sx + 1] + row[sx + 2]) /
                             16.0F;
                } else {
                    out[x] = (tap(sx - 2) + 4.0F * tap(sx - 1) + 6.0F * tap(sx) + 4.0F * tap(sx + 1) + tap(sx + 2)) /
                             16.0F;
                }
            }
        }
    });
    LumaImage result(width, height);
    const int sh = image.height;
    parallelFor(height, [&](int begin, int end) {
        for (int y = begin; y < end; ++y) {
            const int sy = 2 * y;
            const auto rowAt = [&](int r) {
                return &horizontal.pixels[static_cast<std::size_t>(std::clamp(r, 0, sh - 1)) *
                                          static_cast<std::size_t>(width)];
            };
            const float* r0 = rowAt(sy - 2);
            const float* r1 = rowAt(sy - 1);
            const float* r2 = rowAt(sy);
            const float* r3 = rowAt(sy + 1);
            const float* r4 = rowAt(sy + 2);
            float* out = &result.pixels[static_cast<std::size_t>(y) * static_cast<std::size_t>(width)];
            for (int x = 0; x < width; ++x) {
                out[x] = (r0[x] + 4.0F * r1[x] + 6.0F * r2[x] + 4.0F * r3[x] + r4[x]) / 16.0F;
            }
        }
    });
    return result;
}

ImagePyramid::ImagePyramid(const LumaImage& image, int levels, int minimumSize)
    : ImagePyramid(LumaImage(image), levels, minimumSize) {}

ImagePyramid::ImagePyramid(LumaImage&& image, int levels, int minimumSize) {
    if (image.isEmpty()) {
        return;
    }
    levels_.push_back(std::move(image));
    while (static_cast<int>(levels_.size()) < std::max(1, levels)) {
        const LumaImage& last = levels_.back();
        if (std::min(last.width, last.height) / 2 < minimumSize) {
            break;
        }
        levels_.push_back(downsample(last));
    }
    gradX_.resize(levels_.size());
    gradY_.resize(levels_.size());
    for (std::size_t i = 0; i < levels_.size(); ++i) {
        gradients(levels_[i], &gradX_[i], &gradY_[i]);
    }
}
