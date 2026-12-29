#pragma once

#include "RotoStroke.h"

#include <array>
#include <cstddef>
#include <vector>

// Strokes for kernel Paint. They are binned on a grid over all of them, so a
// pixel only looks at the pieces of strokes that may cover it, in the order
// they were painted: many strokes cost where they lie, not everywhere.
//
//   [0] strokes, [1] [2] cells across and down, [3..6] x y width height of the
//   grid (0..1), [7] index of the first cell
//   per stroke (StrokeFloats): radius (share of the format's height), hardness,
//     opacity, blend (MergeMode), r g b, source (0 the colour, 1 the current
//     picture, 2 the held painting), 1 = another place, matrix from a place to
//     its source (a b x / c d y, pixels of the picture over its height)
//   per piece (PieceFloats): stroke, index of its first vertex, edges
//   vertices x y (0..1) pressure
//   per cell: index of its first entry, entries; the entries: index of a piece
namespace PaintProgram {

inline constexpr int Header = 8;
inline constexpr int StrokeFloats = 15;
inline constexpr int PieceFloats = 3;
inline constexpr int EdgesPerPiece = 8;
inline constexpr int MaximumCells = 64; // each way

enum StrokeIndex : int { Radius = 0, Hardness = 1, Opacity = 2, Blend = 3, Red = 4, Source = 7, Elsewhere = 8, Matrix = 9 };

// The strokes that share one pass: all they take pictures from is `source` at
// `frameOffset`, or the painting before them. `follow`: carried here by the tracker.
struct Pass {
    RotoStroke::Source source = RotoStroke::Source::Painting; // Painting: no other picture
    int frameOffset = 0;
    bool follow = false;
    std::vector<RotoStroke> strokes;
};
std::vector<Pass> passesOf(const std::vector<RotoStroke>& strokes);

std::vector<float> build(const std::vector<RotoStroke>& strokes, double aspect);
// True if every index lies inside the parameters (the GPU reads them).
bool isValid(const std::vector<float>& parameters);
// The strokes in the part `format` (x, y, width, height as shares) of a picture
// of `size`.
void place(std::vector<float>* parameters, const std::array<float, 4>& format, const std::array<float, 2>& size);

} // namespace PaintProgram
