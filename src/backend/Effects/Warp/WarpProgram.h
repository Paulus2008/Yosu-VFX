#pragma once

#include "WarpMesh.h"

#include "backend/Geometry/LensModel.h"

#include <QSize>

#include <array>
#include <vector>

// Parameters of the kernels that bend a picture (GPU: Shaders/Effects/
// warp.glsl, CPU: Kernels/WarpKernels). Positions are shares of the picture;
// EffectChain::placedIn() moves them into a raster that is larger than it.

// Kernel LensDistort. An output pixel at share (u, v) is the lens position
// (u * Across + AcrossShift, v * Down + DownShift); the position the picture
// is read at goes back to a share the same way.
namespace LensProgram {

enum Index : int {
    Across = 0,
    AcrossShift = 1,
    Down = 2,
    DownShift = 3,
    K1 = 4, // k2 k3 p1 p2 follow
    Mode = 9,
    ReadAcross = 10,
    ReadAcrossShift = 11,
    ReadDown = 12,
    ReadDownShift = 13,
    Filter = 14,
    Limit = 15, // LensModel::foldRadius2()
    Floats = 16
};

// The output is ideal and reads the lens picture (Undistort), or the output is
// the lens picture and reads an ideal one (Redistort); as a map: the share read,
// x to the right in red and y upwards in green (the usual STMap).
enum class Output : int { Undistort = 0, Redistort = 1, UndistortMap = 2, RedistortMap = 3 };

// A lens over a format: its middle, and how the picture is squeezed.
struct Lens {
    LensModel model;       // radius 1 = the corner of the unsqueezed format
    double centreX = 0.5;  // shares of the format
    double centreY = 0.5;
    double squeeze = 1.0;  // 2 = 2:1 anamorphic: twice as wide when shown
    double aspect = 16.0 / 9.0; // of the format as stored

    // Lens units per share of the format.
    double across() const noexcept;
    double down() const noexcept;
    // The share of the format on each side that Undistort needs beyond it so no
    // pixel of `margins` (left, top, right, bottom beyond the format, shares of
    // it) is lost; 0 .. limit.
    double overscan(double limit) const;
};

std::vector<float> build(const Lens& lens, Output output, float filter);

} // namespace LensProgram

// Kernel GridWarp: header, source points, destination points (WarpPointFloats
// each), then a lattice over the destination's bounds that says roughly which
// mesh parameters (s, t) lie where. The kernel starts there and refines.
namespace GridProgram {

enum Index : int {
    Columns = 0,
    Rows = 1,
    Mix = 2,     // 0 the picture, 1 the warped one
    Filter = 3,
    Outside = 4, // beyond the grid: 0 nothing, 1 the picture
    Bounds = 5,  // of the lattice: x0 y0 x1 y1
    Format = 9,  // x y width height: shares of the raster the points refer to
    Header = 13
};
inline constexpr int Lattice = 48; // nodes per side
inline constexpr int Steps = 5;    // of the refinement

struct Settings {
    float amount = 1.0F; // 0 = the source grid, 1 = the destination
    float mix = 1.0F;
    float filter = 3.0F;
    bool outside = false;
};

// Empty if nothing moves.
std::vector<float> build(const WarpMesh& source, const WarpMesh& destination, const Settings& settings);
bool isValid(const std::vector<float>& parameters) noexcept;

} // namespace GridProgram

// Kernel Displace: which channels of the map say how far the picture moves (0 .. 3 =
// r g b a, 4 luminance), whether they or their slopes do, the value that stands for
// no shift, pixels per unit, the largest shift in pixels, edge and filter.
namespace DisplaceProgram {

enum Index : int { ChannelX = 0, ChannelY = 1, Slopes = 2, Middle = 3, ScaleX = 4, ScaleY = 5, Limit = 6, Edge = 7, Filter = 8, Floats = 9 };

} // namespace DisplaceProgram

// Kernel CornerPin: header, then per moment of the shutter a sampling matrix
// (9 floats, as kernel Transform). The held picture is the full one, the
// current one its level 2^Level times smaller, for the parts seen from afar.
namespace PinProgram {

enum Index : int { Moments = 0, Filter = 1, Level = 2, Matrices = 3 };
inline constexpr int MaximumMoments = 16;
inline constexpr int MaximumLevel = 3;

} // namespace PinProgram
