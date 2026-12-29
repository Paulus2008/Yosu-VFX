#pragma once

#include "backend/Scene3D/Math/Matrix4.h"

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

// One deep sample as the GPU and the memory hold it: 16 bytes. Colours are
// premultiplied half floats (as deep EXR stores them), distances along the view
// in metres. back > front: a piece of a volume of even density, else a surface.
struct DeepSample {
    std::uint16_t rgba[4] = {0, 0, 0, 0};
    float front = 0.0F;
    float back = 0.0F;
};
static_assert(sizeof(DeepSample) == 16);

// What a sample of a 3D render knows besides (Shaders/Scene3D/numbers.glsl): 20 bytes,
// each entry packed, None = not known.
struct DeepNumbers {
    static constexpr std::uint32_t None = 0xFFFFFFFFU;
    std::uint32_t normal = None;   // in the world, as an octahedron, two times 16 bit
    std::uint32_t velocity = None; // pixels until the next frame, right and up, two halves
    std::array<std::uint32_t, 3> position{None, None, None}; // in the world, metres: three floats

    std::optional<Vec3> normalAt() const;
    std::optional<std::array<float, 2>> velocityAt() const;
    std::optional<Vec3> positionAt() const;
    void setNormal(const Vec3& direction); // of any length; none: not known
    void setVelocity(float right, float up);
    void setPosition(const Vec3& point);
    bool operator==(const DeepNumbers& o) const { return normal == o.normal && velocity == o.velocity && position == o.position; }
};
static_assert(sizeof(DeepNumbers) == 20);

// The distance of what has none: behind everything.
inline constexpr float DeepFar = 1e30F;

// A picture with any number of samples per pixel. The samples of all pixels lie
// one after another, front to back within a pixel; `offsets` (one more than there
// are pixels) says where those of each begin, the last entry is their number.
struct DeepImage {
    int width = 0;
    int height = 0;
    std::vector<std::uint32_t> offsets;
    std::vector<DeepSample> samples;
    std::vector<DeepNumbers> numbers; // of each sample, or empty

    bool isEmpty() const noexcept { return width <= 0 || height <= 0; }
    std::size_t pixels() const noexcept { return static_cast<std::size_t>(width) * static_cast<std::size_t>(height); }
    std::size_t bytes() const noexcept { return offsets.size() * sizeof(std::uint32_t) + samples.size() * sizeof(DeepSample) +
               numbers.size() * sizeof(DeepNumbers);
    }

    // Whether the offsets fit the size and the samples (files are not trusted).
    bool isValid() const noexcept;
    // Each pixel front to back; equal distances keep their order.
    void sort();
    // What a camera sees: premultiplied r g b a and the distance of the nearest
    // sample (0 = none) of `pixel`. Volumes that overlap are cut where one begins or ends.
    void flatten(std::size_t pixel, float rgba[4], float* distance) const;
};
