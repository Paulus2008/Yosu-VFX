#include "FrameQuality.h"

#include <algorithm>
#include <cmath>

FrameQuality FrameQuality::measure(const LumaImage& image, const std::vector<float>& weights) {
    FrameQuality quality;
    if (image.isEmpty()) {
        return quality;
    }
    double luma = 0.0;
    double detail = 0.0;
    double weight = 0.0;
    std::array<double, Bins> histogram{};
    // Every second pixel is plenty for statistics.
    for (int y = 1; y + 1 < image.height; y += 2) {
        for (int x = 1; x + 1 < image.width; x += 2) {
            const double w =
                weights.empty()
                    ? 1.0
                    : weights[static_cast<std::size_t>(y) * static_cast<std::size_t>(image.width) +
                              static_cast<std::size_t>(x)];
            if (w <= 0.0) {
                continue;
            }
            const float value = image.at(x, y);
            const float gx = 0.5F * (image.at(x + 1, y) - image.at(x - 1, y));
            const float gy = 0.5F * (image.at(x, y + 1) - image.at(x, y - 1));
            luma += w * value;
            detail += w * std::sqrt(gx * gx + gy * gy);
            weight += w;
            const int bin = std::clamp(static_cast<int>(value * Bins), 0, Bins - 1);
            histogram[static_cast<std::size_t>(bin)] += w;
        }
    }
    if (weight <= 0.0) {
        return quality;
    }
    quality.meanLuma = static_cast<float>(luma / weight);
    quality.detail = static_cast<float>(detail / weight);
    for (int i = 0; i < Bins; ++i) {
        quality.histogram[static_cast<std::size_t>(i)] =
            static_cast<float>(histogram[static_cast<std::size_t>(i)] / weight);
    }
    return quality;
}

float histogramDistance(const FrameQuality& a, const FrameQuality& b) {
    double coefficient = 0.0;
    for (int i = 0; i < FrameQuality::Bins; ++i) {
        coefficient += std::sqrt(static_cast<double>(a.histogram[static_cast<std::size_t>(i)]) *
                                 b.histogram[static_cast<std::size_t>(i)]);
    }
    return static_cast<float>(std::sqrt(std::max(0.0, 1.0 - coefficient)));
}
