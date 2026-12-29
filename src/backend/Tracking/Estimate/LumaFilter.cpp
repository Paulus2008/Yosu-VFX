#include "LumaFilter.h"

#include "backend/Concurrency/Parallel.h"

#include <cstdint>

namespace {

constexpr int WindowShare = 32;        // radius = height / this
constexpr float SmallestSpread = 0.006F;
constexpr float GrainSpread = 0.5F;    // of the grain that is left, counted as no detail
constexpr float Contrast = 0.2F;       // the result is about 0.5 +- this, as a usual picture
constexpr int Rows = 8;                // least per thread

// 1 2 1 both ways, clamped at the edge.
LumaImage smoothed(const LumaImage& image) {
    LumaImage across(image.width, image.height);
    LumaImage result(image.width, image.height);
    parallelFor(image.height, [&](int begin, int end) {
        for (int y = begin; y < end; ++y) {
            for (int x = 0; x < image.width; ++x) {
                across.at(x, y) = 0.25F * (image.clamped(x - 1, y) + image.clamped(x + 1, y)) + 0.5F * image.at(x, y);
            }
        }
    }, Rows);
    parallelFor(image.height, [&](int begin, int end) {
        for (int y = begin; y < end; ++y) {
            for (int x = 0; x < image.width; ++x) {
                result.at(x, y) = 0.25F * (across.clamped(x, y - 1) + across.clamped(x, y + 1)) + 0.5F * across.at(x, y);
            }
        }
    }, Rows);
    return result;
}

// Mean and mean square of a (2 radius + 1)^2 window, cut off at the edges, at
// the same cost for every radius: running sums across, then down.
struct WindowSums {
    int width;
    std::vector<double> value;
    std::vector<double> square;

    explicit WindowSums(const LumaImage& image)
        : width(image.width + 1), value(static_cast<std::size_t>(width) * static_cast<std::size_t>(image.height + 1)), square(value.size()) {
        // Summed-area tables; the row sums run on all cores.
        parallelFor(image.height, [&](int begin, int end) {
            for (int y = begin; y < end; ++y) {
                double sum = 0.0;
                double squares = 0.0;
                for (int x = 0; x < image.width; ++x) {
                    const double v = image.at(x, y);
                    sum += v;
                    squares += v * v;
                    value[at(x + 1, y + 1)] = sum;
                    square[at(x + 1, y + 1)] = squares;
                }
            }
        }, Rows);
        for (int y = 1; y <= image.height; ++y) {
            for (int x = 1; x < width; ++x) {
                value[at(x, y)] += value[at(x, y - 1)];
                square[at(x, y)] += square[at(x, y - 1)];
            }
        }
    }
    std::size_t at(int x, int y) const { return static_cast<std::size_t>(y) * static_cast<std::size_t>(width) + static_cast<std::size_t>(x); }
    static double sum(const std::vector<double>& table, std::size_t a, std::size_t b, std::size_t c, std::size_t d) {
        return table[d] - table[b] - table[c] + table[a];
    }
};

} // namespace

namespace LumaFilters {

float grainOf(const LumaImage& image) {
    if (image.width < 3 || image.height < 3) {
        return 0.0F;
    }
    // Median, not mean: edges are no grain. A histogram, so it costs one pass.
    constexpr int Bins = 1024;
    constexpr float Range = 1.0F;
    std::vector<int> histogram(Bins);
    std::int64_t count = 0;
    for (int y = 1; y + 1 < image.height; y += 2) {
        for (int x = 1; x + 1 < image.width; x += 2) {
            const float value = image.at(x - 1, y - 1) + image.at(x + 1, y - 1) + image.at(x - 1, y + 1) + image.at(x + 1, y + 1) -
                                2.0F * (image.at(x, y - 1) + image.at(x, y + 1) + image.at(x - 1, y) + image.at(x + 1, y)) + 4.0F * image.at(x, y);
            const float bin = std::abs(value) / Range * Bins;
            ++histogram[bin < Bins ? static_cast<std::size_t>(bin) : Bins - 1]; // not a number: the last
            ++count;
        }
    }
    std::int64_t seen = 0;
    int middle = 0;
    while (middle < Bins - 1 && (seen += histogram[static_cast<std::size_t>(middle)]) * 2 < count) {
        ++middle;
    }
    // The filter has a gain of 6 on white noise; median -> deviation.
    return (static_cast<float>(middle) + 0.5F) / Bins * Range * 1.4826F / 6.0F;
}

void apply(LumaFilter filter, LumaImage* image) {
    if (filter == LumaFilter::None || image->isEmpty()) {
        return;
    }
    const float grain = grainOf(*image);
    const LumaImage source = smoothed(*image); // leaves 3/8 of white noise
    const float floor = std::max(SmallestSpread, GrainSpread * 0.375F * grain);
    const int radius = std::max(4, image->height / WindowShare);
    const WindowSums sums(source);
    parallelFor(image->height, [&](int begin, int end) {
        for (int y = begin; y < end; ++y) {
            const int y0 = std::max(0, y - radius);
            const int y1 = std::min(image->height, y + radius + 1);
            for (int x = 0; x < image->width; ++x) {
                const int x0 = std::max(0, x - radius);
                const int x1 = std::min(image->width, x + radius + 1);
                const std::size_t a = sums.at(x0, y0), b = sums.at(x1, y0), c = sums.at(x0, y1), d = sums.at(x1, y1);
                const double count = static_cast<double>(x1 - x0) * (y1 - y0);
                const double mean = WindowSums::sum(sums.value, a, b, c, d) / count;
                const auto detail = static_cast<float>(source.at(x, y) - mean);
                if (filter == LumaFilter::HighPass) {
                    image->at(x, y) = 0.5F + detail;
                    continue;
                }
                const auto variance = static_cast<float>(std::max(0.0, WindowSums::sum(sums.square, a, b, c, d) / count - mean * mean));
                image->at(x, y) = 0.5F + Contrast * detail / std::sqrt(variance + floor * floor);
            }
        }
    }, Rows);
}

} // namespace LumaFilters
