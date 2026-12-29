#pragma once

#include "backend/Scene3D/Math/Matrix4.h"

#include <array>
#include <cstdint>
#include <memory>
#include <vector>

// Triangles as the solvers take them: three corners each, in one space.
struct SimulationTriangle {
    Vec3 a, b, c;
};

// The distance to a surface on a grid, negative inside. Where a mesh is open there
// is no inside: the distance is positive on both sides of it.
struct SignedDistance {
    Vec3 origin; // of the first sample
    float cell = 1.0F;
    std::array<std::int32_t, 3> size{0, 0, 0};
    std::vector<float> values; // x fastest

    bool isEmpty() const noexcept { return values.empty(); }
    // Of a point in the space of the triangles; outside the grid from its edge on.
    float at(const Vec3& point) const;

    // `resolution` samples along the longest side, two more around it.
    static SignedDistance of(const std::vector<SimulationTriangle>& triangles, int resolution);
};
