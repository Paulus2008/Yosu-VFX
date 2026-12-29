#include "WarpMesh.h"

#include <algorithm>

WarpMesh WarpMesh::regular(int columns, int rows) {
    WarpMesh mesh;
    mesh.columns = std::clamp(columns, MinimumPoints, MaximumPoints);
    mesh.rows = std::clamp(rows, MinimumPoints, MaximumPoints);
    const float stepX = 1.0F / static_cast<float>(mesh.columns - 1);
    const float stepY = 1.0F / static_cast<float>(mesh.rows - 1);
    mesh.points.reserve(static_cast<std::size_t>(mesh.columns) * static_cast<std::size_t>(mesh.rows));
    for (int row = 0; row < mesh.rows; ++row) {
        for (int column = 0; column < mesh.columns; ++column) {
            mesh.points.push_back({static_cast<float>(column) * stepX, static_cast<float>(row) * stepY, stepX / 3.0F, 0.0F,
                                   0.0F, stepY / 3.0F});
        }
    }
    return mesh;
}

// Mirrored in Shaders/Effects/warp.glsl (warpSurface).
WarpMesh::Surface WarpMesh::surface(const float* points, int columns, int rows, float s, float t) noexcept {
    const int column = std::clamp(static_cast<int>(std::floor(s)), 0, columns - 2);
    const int row = std::clamp(static_cast<int>(std::floor(t)), 0, rows - 2);
    const float u = s - static_cast<float>(column);
    const float v = t - static_cast<float>(row);
    const auto weights = [](float x, float* b, float* d) {
        const float y = 1.0F - x;
        b[0] = y * y * y;
        b[1] = 3.0F * x * y * y;
        b[2] = 3.0F * x * x * y;
        b[3] = x * x * x;
        d[0] = -3.0F * y * y;
        d[1] = 3.0F * y * y - 6.0F * x * y;
        d[2] = 6.0F * x * y - 3.0F * x * x;
        d[3] = 3.0F * x * x;
    };
    float bu[4];
    float du[4];
    float bv[4];
    float dv[4];
    weights(u, bu, du);
    weights(v, bv, dv);
    // The control points gather at the corners: a corner stands for its own
    // point, the one along the row, along the column, and both.
    Surface result;
    for (int j = 0; j < 2; ++j) {
        for (int i = 0; i < 2; ++i) {
            const float* p = points + static_cast<std::size_t>((row + j) * columns + column + i) * WarpPointFloats;
            const float signU = i == 0 ? 1.0F : -1.0F;
            const float signV = j == 0 ? 1.0F : -1.0F;
            const float outerU = bu[i * 3];
            const float innerU = bu[1 + i];
            const float outerV = bv[j * 3];
            const float innerV = bv[1 + j];
            const float slopeOuterU = du[i * 3];
            const float slopeInnerU = du[1 + i];
            const float slopeOuterV = dv[j * 3];
            const float slopeInnerV = dv[1 + j];
            for (std::size_t axis = 0; axis < 2; ++axis) {
                const float at = p[axis];
                const float handleU = signU * p[2 + axis];
                const float handleV = signV * p[4 + axis];
                result.at[axis] += at * (outerU + innerU) * (outerV + innerV) + handleU * innerU * (outerV + innerV) +
                                   handleV * innerV * (outerU + innerU);
                result.ds[axis] += at * (slopeOuterU + slopeInnerU) * (outerV + innerV) +
                                   handleU * slopeInnerU * (outerV + innerV) + handleV * innerV * (slopeOuterU + slopeInnerU);
                result.dt[axis] += at * (outerU + innerU) * (slopeOuterV + slopeInnerV) +
                                   handleU * innerU * (slopeOuterV + slopeInnerV) + handleV * slopeInnerV * (outerU + innerU);
            }
        }
    }
    return result;
}

WarpMesh WarpMesh::resampled(int newColumns, int newRows) const {
    WarpMesh result = regular(newColumns, newRows);
    if (!isValid()) {
        return result;
    }
    const float stepS = static_cast<float>(columns - 1) / static_cast<float>(result.columns - 1);
    const float stepT = static_cast<float>(rows - 1) / static_cast<float>(result.rows - 1);
    for (int row = 0; row < result.rows; ++row) {
        for (int column = 0; column < result.columns; ++column) {
            const Surface here = surface(static_cast<float>(column) * stepS, static_cast<float>(row) * stepT);
            result.points[result.index(column, row)] = {here.at[0], here.at[1], here.ds[0] * stepS / 3.0F, here.ds[1] * stepS / 3.0F,
                                                        here.dt[0] * stepT / 3.0F, here.dt[1] * stepT / 3.0F};
        }
    }
    return result;
}

void WarpMesh::smoothHandles() {
    if (!isValid()) {
        return;
    }
    const auto handle = [this](int column, int row, int stepColumn, int stepRow, int count, int at) {
        const WarpPoint& after = points[index(column + (at < count - 1 ? stepColumn : 0), row + (at < count - 1 ? stepRow : 0))];
        const WarpPoint& before = points[index(column - (at > 0 ? stepColumn : 0), row - (at > 0 ? stepRow : 0))];
        const float share = 1.0F / (3.0F * static_cast<float>((at < count - 1 ? 1 : 0) + (at > 0 ? 1 : 0)));
        return std::array<float, 2>{(after.x - before.x) * share, (after.y - before.y) * share};
    };
    for (int row = 0; row < rows; ++row) {
        for (int column = 0; column < columns; ++column) {
            const std::array<float, 2> u = handle(column, row, 1, 0, columns, column);
            const std::array<float, 2> v = handle(column, row, 0, 1, rows, row);
            WarpPoint& point = points[index(column, row)];
            point.ux = u[0];
            point.uy = u[1];
            point.vx = v[0];
            point.vy = v[1];
        }
    }
}
