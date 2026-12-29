#include "DeepImage.h"

#include "backend/Concurrency/Parallel.h"
#include "backend/RenderCore/Scene3D/HalfFloat.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <numeric>

namespace {

float folded(std::uint32_t bits) { return std::max(static_cast<float>(static_cast<std::int16_t>(bits & 0xFFFFU)) / 32767.0F, -1.0F); }
std::uint32_t packed(float value) {
    return static_cast<std::uint16_t>(static_cast<std::int16_t>(std::lround(std::clamp(value, -1.0F, 1.0F) * 32767.0F)));
}
template <typename To, typename From>
To bitsOf(From from) {
    static_assert(sizeof(To) == sizeof(From));
    To to;
    std::memcpy(&to, &from, sizeof to);
    return to;
}

constexpr float Solid = 0.9999F; // this alpha hides what is behind it

struct Part {
    float rgba[4];
    float front;
    float back;
    bool isVolume() const noexcept { return back > front && rgba[3] < Solid; }
};

Part partOf(const DeepSample& sample) {
    Part part{{}, sample.front, sample.back};
    for (int c = 0; c < 4; ++c) {
        part.rgba[c] = halfToFloat(sample.rgba[c]);
    }
    return part;
}

} // namespace

std::optional<Vec3> DeepNumbers::normalAt() const {
    if (normal == None) {
        return std::nullopt;
    }
    Vec3 n{folded(normal), folded(normal >> 16), 0.0F};
    n.z = 1.0F - std::fabs(n.x) - std::fabs(n.y);
    const float back = std::max(-n.z, 0.0F);
    n.x += n.x >= 0.0F ? -back : back;
    n.y += n.y >= 0.0F ? -back : back;
    return normalized(n);
}
void DeepNumbers::setNormal(const Vec3& direction) {
    const float sum = std::fabs(direction.x) + std::fabs(direction.y) + std::fabs(direction.z);
    if (!(sum > 0.0F) || !std::isfinite(sum)) {
        normal = None;
        return;
    }
    float x = direction.x / sum;
    float y = direction.y / sum;
    if (direction.z < 0.0F) {
        const float across = (1.0F - std::fabs(y)) * (x >= 0.0F ? 1.0F : -1.0F);
        y = (1.0F - std::fabs(x)) * (y >= 0.0F ? 1.0F : -1.0F);
        x = across;
    }
    normal = packed(x) | packed(y) << 16;
    normal = normal == None ? 0xFFFEFFFFU : normal;
}
std::optional<std::array<float, 2>> DeepNumbers::velocityAt() const {
    if (velocity == None) {
        return std::nullopt;
    }
    return std::array<float, 2>{halfToFloat(static_cast<std::uint16_t>(velocity)), halfToFloat(static_cast<std::uint16_t>(velocity >> 16))};
}
void DeepNumbers::setVelocity(float right, float up) {
    velocity = std::isfinite(right) && std::isfinite(up) ? static_cast<std::uint32_t>(floatToHalf(right)) | static_cast<std::uint32_t>(floatToHalf(up)) << 16 : None;
}
std::optional<Vec3> DeepNumbers::positionAt() const {
    return position[0] == None ? std::nullopt : std::optional(Vec3{bitsOf<float>(position[0]), bitsOf<float>(position[1]), bitsOf<float>(position[2])});
}
void DeepNumbers::setPosition(const Vec3& point) {
    const bool known = std::isfinite(point.x) && std::isfinite(point.y) && std::isfinite(point.z);
    position = known ? std::array<std::uint32_t, 3>{bitsOf<std::uint32_t>(point.x), bitsOf<std::uint32_t>(point.y), bitsOf<std::uint32_t>(point.z)}
                     : std::array<std::uint32_t, 3>{None, None, None};
}

bool DeepImage::isValid() const noexcept {
    return !isEmpty() && (numbers.empty() || numbers.size() == samples.size()) && offsets.size() == pixels() + 1 && offsets.front() == 0 && offsets.back() == samples.size() &&
           std::is_sorted(offsets.begin(), offsets.end());
}

void DeepImage::sort() {
    const auto nearer = [](const DeepSample& a, const DeepSample& b) { return a.front < b.front; };
    parallelFor(height, [&](int begin, int end) {
        std::vector<std::uint32_t> order;
        std::vector<DeepSample> sorted;
        std::vector<DeepNumbers> along;
        const auto row = static_cast<std::size_t>(width);
        for (std::size_t pixel = static_cast<std::size_t>(begin) * row; pixel < static_cast<std::size_t>(end) * row; ++pixel) {
            const auto first = samples.begin() + static_cast<std::ptrdiff_t>(offsets[pixel]);
            const auto last = samples.begin() + static_cast<std::ptrdiff_t>(offsets[pixel + 1]);
            if (std::is_sorted(first, last, nearer)) { // files mostly are
                continue;
            }
            if (numbers.empty()) {
                std::stable_sort(first, last, nearer);
                continue;
            }
            order.resize(static_cast<std::size_t>(last - first));
            std::iota(order.begin(), order.end(), offsets[pixel]);
            std::stable_sort(order.begin(), order.end(), [&](std::uint32_t a, std::uint32_t b) { return nearer(samples[a], samples[b]); });
            sorted.clear();
            along.clear();
            for (const std::uint32_t i : order) {
                sorted.push_back(samples[i]);
                along.push_back(numbers[i]);
            }
            std::copy(sorted.begin(), sorted.end(), first);
            std::copy(along.begin(), along.end(), numbers.begin() + static_cast<std::ptrdiff_t>(offsets[pixel]));
        }
    });
}

// The same steps as flatten() in Shaders/deep.comp.
void DeepImage::flatten(std::size_t pixel, float rgba[4], float* distance) const {
    std::fill(rgba, rgba + 4, 0.0F);
    *distance = 0.0F;
    float through = 1.0F;
    const auto over = [&](const float* color) {
        for (int c = 0; c < 4; ++c) {
            rgba[c] += through * color[c];
        }
        through *= 1.0F - color[3];
    };
    const std::uint32_t end = offsets[pixel + 1];
    for (std::uint32_t i = offsets[pixel]; i < end && through > 0.0F;) {
        const Part first = partOf(samples[i]);
        if (first.rgba[3] <= 0.0F) {
            ++i;
            continue;
        }
        if (*distance == 0.0F) {
            *distance = first.front;
        }
        // What overlaps from here on.
        float reach = first.isVolume() ? first.back : first.front;
        std::uint32_t stop = i + 1;
        while (stop < end && samples[stop].front < reach) {
            const Part next = partOf(samples[stop++]);
            reach = next.isVolume() ? std::max(reach, next.back) : reach;
        }
        if (stop == i + 1) {
            over(first.rgba);
            ++i;
            continue;
        }
        for (float at = first.front; at < reach && through > 0.0F;) {
            float next = reach;
            float depth = 0.0F; // optical, of all together
            float color[3] = {0.0F, 0.0F, 0.0F};
            for (std::uint32_t s = i; s < stop; ++s) { // surfaces at this distance; where the stretch ends
                const Part part = partOf(samples[s]);
                if (part.front > at) {
                    next = std::min(next, part.front);
                } else if (part.isVolume() && part.back > at) {
                    next = std::min(next, part.back);
                } else if (!part.isVolume() && part.front == at) {
                    over(part.rgba);
                }
            }
            for (std::uint32_t s = i; s < stop; ++s) {
                const Part part = partOf(samples[s]);
                if (!part.isVolume() || part.front > at || part.back <= at || part.rgba[3] <= 0.0F) {
                    continue;
                }
                const float share = -std::log(1.0F - part.rgba[3]) * (next - at) / (part.back - part.front);
                depth += share;
                for (int c = 0; c < 3; ++c) {
                    color[c] += part.rgba[c] / part.rgba[3] * share;
                }
            }
            if (depth > 0.0F) {
                const float alpha = 1.0F - std::exp(-depth);
                const float merged[4] = {color[0] / depth * alpha, color[1] / depth * alpha, color[2] / depth * alpha, alpha};
                over(merged);
            }
            at = next;
        }
        i = stop;
    }
    *distance = *distance < DeepFar ? *distance : 0.0F;
}
