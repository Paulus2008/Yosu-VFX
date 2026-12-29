#include "WarpProgram.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace LensProgram {

double Lens::across() const noexcept {
    const double wide = aspect * squeeze;
    return 2.0 * wide / std::sqrt(wide * wide + 1.0);
}

double Lens::down() const noexcept {
    const double wide = aspect * squeeze;
    return 2.0 / std::sqrt(wide * wide + 1.0);
}

double Lens::overscan(double limit) const {
    if (!model.isActive()) {
        return 0.0;
    }
    constexpr int Points = 48; // per side
    const double fold = model.foldRadius2();
    double needed = 0.0;
    for (int i = 0; i <= Points; ++i) {
        const double t = static_cast<double>(i) / Points;
        const std::array<std::array<double, 2>, 4> sides{{{t, 0.0}, {t, 1.0}, {0.0, t}, {1.0, t}}};
        for (const std::array<double, 2>& at : sides) {
            const std::optional<LensModel::Point> point =
                model.undistort((at[0] - centreX) * across(), (at[1] - centreY) * down(), fold);
            if (!point) {
                return limit;
            }
            const double u = point->x / across() + centreX;
            const double v = point->y / down() + centreY;
            needed = std::max({needed, -u, u - 1.0, -v, v - 1.0});
        }
    }
    return std::min(needed, limit);
}

std::vector<float> build(const Lens& lens, Output output, float filter) {
    std::vector<float> p(Floats, 0.0F);
    const auto number = [](double value) { return static_cast<float>(value); };
    p[Across] = number(lens.across());
    p[AcrossShift] = number(-lens.centreX * lens.across());
    p[Down] = number(lens.down());
    p[DownShift] = number(-lens.centreY * lens.down());
    p[K1] = number(lens.model.k1);
    p[K1 + 1] = number(lens.model.k2);
    p[K1 + 2] = number(lens.model.k3);
    p[K1 + 3] = number(lens.model.p1);
    p[K1 + 4] = number(lens.model.p2);
    p[Mode] = static_cast<float>(static_cast<int>(output));
    p[ReadAcross] = number(1.0 / lens.across());
    p[ReadAcrossShift] = number(lens.centreX);
    p[ReadDown] = number(1.0 / lens.down());
    p[ReadDownShift] = number(lens.centreY);
    p[Filter] = filter;
    p[Limit] = number(std::min(lens.model.foldRadius2(), LensModel::NoLimit));
    return p;
}

} // namespace LensProgram

namespace GridProgram {

namespace {

// Writes (s, t) of the triangle to every node of the lattice inside it.
struct Rasterizer {
    std::vector<float>& nodes; // Lattice x Lattice x 2, s < 0 = nothing yet
    float x0;
    float y0;
    float perX; // nodes per share
    float perY;

    struct Corner {
        float x, y, s, t;
    };

    void triangle(const Corner& a, const Corner& b, const Corner& c) const {
        const auto across = [this](const Corner& k) { return (k.x - x0) * perX; };
        const auto down = [this](const Corner& k) { return (k.y - y0) * perY; };
        const float ax = across(a), ay = down(a), bx = across(b), by = down(b), cx = across(c), cy = down(c);
        const float area = (bx - ax) * (cy - ay) - (by - ay) * (cx - ax);
        if (std::abs(area) < 1e-12F) {
            return;
        }
        const int left = std::max(0, static_cast<int>(std::ceil(std::min({ax, bx, cx}) - 1e-4F)));
        const int right = std::min(Lattice - 1, static_cast<int>(std::floor(std::max({ax, bx, cx}) + 1e-4F)));
        const int top = std::max(0, static_cast<int>(std::ceil(std::min({ay, by, cy}) - 1e-4F)));
        const int bottom = std::min(Lattice - 1, static_cast<int>(std::floor(std::max({ay, by, cy}) + 1e-4F)));
        constexpr float Reach = -1e-4F;
        for (int y = top; y <= bottom; ++y) {
            for (int x = left; x <= right; ++x) {
                const auto px = static_cast<float>(x);
                const auto py = static_cast<float>(y);
                const float wb = ((px - ax) * (cy - ay) - (py - ay) * (cx - ax)) / area;
                const float wc = ((bx - ax) * (py - ay) - (by - ay) * (px - ax)) / area;
                const float wa = 1.0F - wb - wc;
                if (wa >= Reach && wb >= Reach && wc >= Reach) {
                    float* node = nodes.data() + static_cast<std::size_t>(y * Lattice + x) * 2;
                    node[0] = std::max(0.0F, wa * a.s + wb * b.s + wc * c.s);
                    node[1] = std::max(0.0F, wa * a.t + wb * b.t + wc * c.t);
                }
            }
        }
    }
};

// Nodes beside the mesh take over their nearest neighbour, ring by ring.
void spread(std::vector<float>* nodes) {
    std::vector<float> next = *nodes;
    for (int ring = 0; ring < Lattice; ++ring) {
        bool open = false;
        for (int y = 0; y < Lattice; ++y) {
            for (int x = 0; x < Lattice; ++x) {
                const std::size_t at = static_cast<std::size_t>(y * Lattice + x) * 2;
                if ((*nodes)[at] >= 0.0F) {
                    continue;
                }
                open = true;
                constexpr int Around[4][2] = {{-1, 0}, {1, 0}, {0, -1}, {0, 1}};
                for (const auto& step : Around) {
                    const int nx = x + step[0];
                    const int ny = y + step[1];
                    if (nx < 0 || ny < 0 || nx >= Lattice || ny >= Lattice) {
                        continue;
                    }
                    const std::size_t from = static_cast<std::size_t>(ny * Lattice + nx) * 2;
                    if ((*nodes)[from] >= 0.0F) {
                        next[at] = (*nodes)[from];
                        next[at + 1] = (*nodes)[from + 1];
                        break;
                    }
                }
            }
        }
        if (!open) {
            return;
        }
        *nodes = next;
    }
}

} // namespace

std::vector<float> build(const WarpMesh& source, const WarpMesh& destination, const Settings& settings) {
    if (!source.isValid() || !destination.isValid() || source.columns != destination.columns ||
        source.rows != destination.rows || settings.mix <= 0.0F || settings.amount == 0.0F || source == destination) {
        return {};
    }
    const int columns = source.columns;
    const int rows = source.rows;
    const std::size_t floats = source.points.size() * WarpPointFloats;
    std::vector<float> p;
    p.reserve(Header + 2 * floats + Lattice * Lattice * 2);
    p.assign(Header, 0.0F);
    p.insert(p.end(), &source.points.front().x, &source.points.front().x + floats);
    p.insert(p.end(), &destination.points.front().x, &destination.points.front().x + floats);
    float* target = p.data() + Header + floats;
    for (std::size_t i = 0; i < floats; ++i) {
        const float from = p[Header + i];
        target[i] = from + (target[i] - from) * settings.amount;
    }

    // The mesh as small quads, then onto the lattice.
    const int perPatch = std::clamp(96 / std::max(columns, rows), 3, 12);
    const int across = (columns - 1) * perPatch + 1;
    const int down = (rows - 1) * perPatch + 1;
    std::vector<Rasterizer::Corner> corners;
    corners.reserve(static_cast<std::size_t>(across) * static_cast<std::size_t>(down));
    float x0 = std::numeric_limits<float>::max(), y0 = x0, x1 = -x0, y1 = -x0;
    for (int j = 0; j < down; ++j) {
        for (int i = 0; i < across; ++i) {
            const float s = static_cast<float>(i) / static_cast<float>(perPatch);
            const float t = static_cast<float>(j) / static_cast<float>(perPatch);
            const WarpMesh::Surface at = WarpMesh::surface(target, columns, rows, s, t);
            corners.push_back({at.at[0], at.at[1], s, t});
            x0 = std::min(x0, at.at[0]);
            x1 = std::max(x1, at.at[0]);
            y0 = std::min(y0, at.at[1]);
            y1 = std::max(y1, at.at[1]);
        }
    }
    if (!std::isfinite(x0 + x1 + y0 + y1) || x1 - x0 < 1e-6F || y1 - y0 < 1e-6F) {
        return {};
    }
    std::vector<float> nodes(static_cast<std::size_t>(Lattice * Lattice) * 2, -1.0F);
    const Rasterizer raster{nodes, x0, y0, static_cast<float>(Lattice - 1) / (x1 - x0), static_cast<float>(Lattice - 1) / (y1 - y0)};
    for (int j = 0; j + 1 < down; ++j) {
        for (int i = 0; i + 1 < across; ++i) {
            const Rasterizer::Corner* a = &corners[static_cast<std::size_t>(j * across + i)];
            raster.triangle(a[0], a[1], a[across]);
            raster.triangle(a[across + 1], a[across], a[1]);
        }
    }
    spread(&nodes);

    p[Columns] = static_cast<float>(columns);
    p[Rows] = static_cast<float>(rows);
    p[Mix] = std::min(settings.mix, 1.0F);
    p[Filter] = settings.filter;
    p[Outside] = settings.outside ? 1.0F : 0.0F;
    p[Bounds] = x0;
    p[Bounds + 1] = y0;
    p[Bounds + 2] = x1;
    p[Bounds + 3] = y1;
    p[Format] = 0.0F;
    p[Format + 1] = 0.0F;
    p[Format + 2] = 1.0F;
    p[Format + 3] = 1.0F;
    p.insert(p.end(), nodes.begin(), nodes.end());
    return p;
}

bool isValid(const std::vector<float>& parameters) noexcept {
    if (parameters.size() < Header) {
        return false;
    }
    const auto columns = static_cast<int>(parameters[Columns]);
    const auto rows = static_cast<int>(parameters[Rows]);
    return columns >= WarpMesh::MinimumPoints && columns <= WarpMesh::MaximumPoints && rows >= WarpMesh::MinimumPoints &&
           rows <= WarpMesh::MaximumPoints &&
           parameters.size() == static_cast<std::size_t>(Header + 2 * columns * rows * WarpPointFloats + Lattice * Lattice * 2);
}

} // namespace GridProgram
