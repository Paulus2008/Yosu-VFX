#pragma once

#include <array>
#include <cmath>
#include <cstddef>
#include <vector>

// A point of a warp grid and its two Bézier handles, all in shares of the
// picture. `u` leads to the next point of the row, `v` to that of the column;
// the handles on the other sides mirror them, so the surface stays smooth.
struct WarpPoint {
    float x = 0.0F;
    float y = 0.0F;
    float ux = 0.0F;
    float uy = 0.0F;
    float vx = 0.0F;
    float vy = 0.0F;

    bool operator==(const WarpPoint& o) const noexcept {
        return x == o.x && y == o.y && ux == o.ux && uy == o.uy && vx == o.vx && vy == o.vy;
    }
};

inline constexpr int WarpPointFloats = 6;
static_assert(sizeof(WarpPoint) == WarpPointFloats * sizeof(float), "WarpPoints are read as plain floats");

// A mesh of bicubic patches through columns x rows points (Coons patches whose
// sides are cubic Bézier curves: the inner control points follow from the
// handles). Its parameters run 0 .. columns - 1 and 0 .. rows - 1.
struct WarpMesh {
    static constexpr int MinimumPoints = 3;
    static constexpr int MaximumPoints = 32;

    int columns = 0;
    int rows = 0;
    std::vector<WarpPoint> points; // row by row

    // The regular grid over the whole picture: the identity.
    static WarpMesh regular(int columns, int rows);
    bool isValid() const noexcept {
        return columns >= MinimumPoints && columns <= MaximumPoints && rows >= MinimumPoints && rows <= MaximumPoints &&
               points.size() == static_cast<std::size_t>(columns) * static_cast<std::size_t>(rows);
    }
    std::size_t index(int column, int row) const noexcept {
        return static_cast<std::size_t>(row) * static_cast<std::size_t>(columns) + static_cast<std::size_t>(column);
    }

    struct Surface {
        std::array<float, 2> at{};
        std::array<float, 2> ds{}; // change per step of s
        std::array<float, 2> dt{};
    };
    // Also beyond the mesh, where its border patches go on.
    Surface surface(float s, float t) const noexcept { return surface(&points.front().x, columns, rows, s, t); }
    // The same on plain floats (the kernel's parameters).
    static Surface surface(const float* points, int columns, int rows, float s, float t) noexcept;

    // The same surface shape with another number of points.
    WarpMesh resampled(int newColumns, int newRows) const;
    // Handles that let the curves run smoothly through all points.
    void smoothHandles();

    bool operator==(const WarpMesh& o) const { return columns == o.columns && rows == o.rows && points == o.points; }
    bool operator!=(const WarpMesh& o) const { return !(*this == o); }
};
