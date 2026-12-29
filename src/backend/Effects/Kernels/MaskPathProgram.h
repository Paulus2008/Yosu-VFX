#pragma once

#include "backend/Effects/Roto/BezierPath.h"

#include <array>
#include <cstddef>
#include <vector>

// Parameters of kernel MaskPath: shapes as polylines in chunks with bounding
// boxes, so a pixel only walks the edges near it. With motion blur the shapes of
// every moment of the shutter, whose masks are averaged.
//
//   [0] shapes of a moment, [1] feather px, [2] invert, [3] opacity, [4] index
//   of the falloff program, [5] moments, [6] px the edge moves out, then per moment and shape (ShapeFloats)
//     first chunk (index), chunks, combine, half stroke px (0 = filled)
//   per chunk (ChunkFloats): first vertex (index), edges, min x y, max x y
//   vertices x y (0..1), feather there (share of the height), the falloff
//   program (MathCurve form)
//
// Across the edge the mask falls from half the feather inside to half the
// feather plus that of the vertex outside.
namespace MaskPathProgram {

inline constexpr int Header = 7;
inline constexpr int ShapeFloats = 4;
inline constexpr int ChunkFloats = 6;
inline constexpr int VertexFloats = 3;
inline constexpr int MaximumMoments = 32;
inline constexpr int EdgesPerChunk = 16;

struct Settings {
    float feather = 0.0F;
    float offset = 0.0F; // px, > 0 grows
    bool invert = false;
    float opacity = 1.0F;
    float strokeWidth = 2.0F; // open shapes, px
    std::vector<float> falloff; // empty = smoothstep
};

// `moments`: the same shapes at each moment, at least one. `size`: the picture
// the curves are subdivided for (quality only).
std::vector<float> build(const std::vector<BezierPath>& moments, const Settings& settings, const QSize& size);
// True if every index lies inside the parameters (the GPU reads them).
bool isValid(const std::vector<float>& parameters);
// The shapes in the part `format` (x, y, width, height as shares) of a picture.
void place(std::vector<float>* parameters, const std::array<float, 4>& format);

} // namespace MaskPathProgram
