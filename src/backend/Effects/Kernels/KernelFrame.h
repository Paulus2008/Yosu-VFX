#pragma once

#include <QImage>

#include <algorithm>
#include <array>
#include <cstddef>
#include <vector>

// Pixels of the CPU reference kernels: straight alpha RGBA float, as the
// images of working_effects.comp.
namespace EffectKernels {

using Pixel = std::array<float, 4>;

class Frame final {
public:
    Frame(int width, int height)
        : width_(width), height_(height),
          pixels_(static_cast<std::size_t>(width) * static_cast<std::size_t>(height)) {}
    explicit Frame(const QImage& image) : Frame(image.width(), image.height()) {
        for (int y = 0; y < height_; ++y) {
            const auto* row = reinterpret_cast<const float*>(image.constScanLine(y));
            for (int x = 0; x < width_; ++x) {
                std::copy(row + x * 4, row + x * 4 + 4, at(x, y).begin());
            }
        }
    }

    int width() const noexcept { return width_; }
    int height() const noexcept { return height_; }
    Pixel& at(int x, int y) { return pixels_[index(x, y)]; }
    // Clamp-to-edge, as fetch() in the shader.
    const Pixel& fetch(int x, int y) const {
        return pixels_[index(std::clamp(x, 0, width_ - 1), std::clamp(y, 0, height_ - 1))];
    }
    // Clamp-to-border: transparent black outside, as fetchBorder().
    Pixel fetchBorder(int x, int y) const {
        return x < 0 || y < 0 || x >= width_ || y >= height_ ? Pixel{} : pixels_[index(x, y)];
    }

    void store(QImage* image) const {
        for (int y = 0; y < height_; ++y) {
            auto* row = reinterpret_cast<float*>(image->scanLine(y));
            for (int x = 0; x < width_; ++x) {
                const Pixel& pixel = pixels_[index(x, y)];
                std::copy(pixel.begin(), pixel.end(), row + x * 4);
            }
        }
    }

private:
    std::size_t index(int x, int y) const noexcept {
        return static_cast<std::size_t>(y) * static_cast<std::size_t>(width_) +
               static_cast<std::size_t>(x);
    }

    int width_ = 0;
    int height_ = 0;
    std::vector<Pixel> pixels_;
};

inline Pixel premultiply(const Pixel& value) {
    return {value[0] * value[3], value[1] * value[3], value[2] * value[3], value[3]};
}

inline Pixel unpremultiply(const Pixel& sum) {
    Pixel result{};
    for (std::size_t c = 0; c < 3; ++c) {
        result[c] = sum[3] > 0.0F ? sum[c] / sum[3] : 0.0F;
    }
    result[3] = sum[3];
    return result;
}

} // namespace EffectKernels
