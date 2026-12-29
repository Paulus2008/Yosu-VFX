#pragma once

#include "backend/Scene3D/Math/Matrix4.h"

#include <array>
#include <cstdint>
#include <string>
#include <vector>

// What a 3D brush has painted into a field, kept as the text of a PaintField node:
//
//   radius strength softness erase|x y z,x y z,...;...
//
// A stroke is a tube round its points. Within one it does not add up, however slowly it was
// drawn; over older ones it lies like paint: in its middle its own strength, at its rim what
// was there. Erasing paints zero.
struct FieldStroke {
    static constexpr std::size_t MostPoints = 4096;
    float radius = 0.2F;   // metres
    float strength = 1.0F;
    float softness = 0.5F; // share of the radius over which it fades
    bool erases = false;
    std::vector<Vec3> points;
};

// Samples of a painted field on the corners of cells, x fastest; of vectors all x, then all
// y, then all z. They cover what is painted and no more.
struct PaintedField {
    Vec3 origin;
    float cell = 1.0F;
    std::array<std::int32_t, 3> size{0, 0, 0};
    std::int32_t parts = 1; // numbers a sample
    std::vector<float> values;

    bool isEmpty() const noexcept { return values.empty(); }
    // Between the samples; nothing outside of them. A scalar three times.
    static Vec3 at(const float* values, const Vec3& origin, float cell, const std::int32_t size[3], bool vectors, const Vec3& point);
};

struct FieldStrokes {
    static constexpr std::int64_t MostSamples = std::int64_t(1) << 24;
    std::vector<FieldStroke> strokes;

    // What cannot be read is left out.
    static FieldStrokes parse(const std::string& text);
    std::string text() const;

    // Within the box, with cells of `cell` metres; larger ones where there would be too many.
    // `vectors`: a stroke gives its strength along the way it was drawn, else the strength.
    // Any thread.
    PaintedField painted(const Vec3& low, const Vec3& high, float cell, bool vectors) const;
};
