#include "SignedDistance.h"

#include "backend/Concurrency/Parallel.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace {

float distanceTo(const SimulationTriangle& t, const Vec3& p) {
    const Vec3 ab = t.b - t.a;
    const Vec3 ac = t.c - t.a;
    const Vec3 ap = p - t.a;
    const float d1 = dot(ab, ap);
    const float d2 = dot(ac, ap);
    const auto to = [&p](const Vec3& q) { return length(p - q); };
    if (d1 <= 0.0F && d2 <= 0.0F) return to(t.a);
    const Vec3 bp = p - t.b;
    const float d3 = dot(ab, bp);
    const float d4 = dot(ac, bp);
    if (d3 >= 0.0F && d4 <= d3) return to(t.b);
    const float vc = d1 * d4 - d3 * d2;
    if (vc <= 0.0F && d1 >= 0.0F && d3 <= 0.0F) return to(t.a + ab * (d1 / std::max(d1 - d3, 1e-30F)));
    const Vec3 cp = p - t.c;
    const float d5 = dot(ab, cp);
    const float d6 = dot(ac, cp);
    if (d6 >= 0.0F && d5 <= d6) return to(t.c);
    const float vb = d5 * d2 - d1 * d6;
    if (vb <= 0.0F && d2 >= 0.0F && d6 <= 0.0F) return to(t.a + ac * (d2 / std::max(d2 - d6, 1e-30F)));
    const float va = d3 * d6 - d5 * d4;
    if (va <= 0.0F && d4 - d3 >= 0.0F && d5 - d6 >= 0.0F) {
        return to(t.b + (t.c - t.b) * ((d4 - d3) / std::max((d4 - d3) + (d5 - d6), 1e-30F)));
    }
    const float sum = std::max(va + vb + vc, 1e-30F);
    return to(t.a + ab * (vb / sum) + ac * (vc / sum));
}

float component(const Vec3& v, int axis) { return axis == 0 ? v.x : axis == 1 ? v.y : v.z; }

class Builder final {
public:
    Builder(const std::vector<SimulationTriangle>& triangles, SignedDistance* out)
        : triangles_(triangles), out_(*out), nearest_(out->values.size(), -1) {}

    void run() {
        measureNear();
        sweep();
        sign();
    }

private:
    std::size_t index(int x, int y, int z) const {
        return static_cast<std::size_t>(x) +
               static_cast<std::size_t>(out_.size[0]) * (static_cast<std::size_t>(y) + static_cast<std::size_t>(out_.size[1]) * static_cast<std::size_t>(z));
    }
    Vec3 pointOf(int x, int y, int z) const {
        return out_.origin + Vec3{static_cast<float>(x), static_cast<float>(y), static_cast<float>(z)} * out_.cell;
    }
    // The samples of an axis within `reach` of a triangle.
    std::pair<int, int> span(const SimulationTriangle& t, int axis, float reach) const {
        const float low = std::min({component(t.a, axis), component(t.b, axis), component(t.c, axis)}) - reach;
        const float high = std::max({component(t.a, axis), component(t.b, axis), component(t.c, axis)}) + reach;
        const float first = component(out_.origin, axis);
        const int most = out_.size[static_cast<std::size_t>(axis)] - 1;
        return {std::clamp(static_cast<int>(std::ceil((low - first) / out_.cell)), 0, most),
                std::clamp(static_cast<int>(std::floor((high - first) / out_.cell)), 0, most)};
    }

    void consider(int x, int y, int z, std::int32_t triangle) {
        if (triangle < 0) {
            return;
        }
        const std::size_t at = index(x, y, z);
        const float d = distanceTo(triangles_[static_cast<std::size_t>(triangle)], pointOf(x, y, z));
        if (d < out_.values[at]) {
            out_.values[at] = d;
            nearest_[at] = triangle;
        }
    }

    // Exact next to the surface: a slice belongs to one thread.
    void measureNear() {
        const float reach = out_.cell * 1.5F;
        parallelFor(out_.size[2], [&](int from, int to) {
            for (std::size_t i = 0; i < triangles_.size(); ++i) {
                const auto [z0, z1] = span(triangles_[i], 2, reach);
                if (z1 < from || z0 >= to) {
                    continue;
                }
                const auto [x0, x1] = span(triangles_[i], 0, reach);
                const auto [y0, y1] = span(triangles_[i], 1, reach);
                for (int z = std::max(z0, from); z <= std::min(z1, to - 1); ++z) {
                    for (int y = y0; y <= y1; ++y) {
                        for (int x = x0; x <= x1; ++x) {
                            consider(x, y, z, static_cast<std::int32_t>(i));
                        }
                    }
                }
            }
        }, 1);
    }

    // Farther away the nearest triangle of a neighbour is the nearest here (or
    // almost): it spreads in the eight directions of the grid.
    void sweep() {
        for (int pass = 0; pass < 2; ++pass) {
            for (int corner = 0; corner < 8; ++corner) {
                const int dx = (corner & 1) != 0 ? -1 : 1;
                const int dy = (corner & 2) != 0 ? -1 : 1;
                const int dz = (corner & 4) != 0 ? -1 : 1;
                const auto walk = [](int step, int size, auto&& body) {
                    for (int i = step > 0 ? 0 : size - 1; i >= 0 && i < size; i += step) {
                        body(i);
                    }
                };
                walk(dz, out_.size[2], [&](int z) {
                    walk(dy, out_.size[1], [&](int y) {
                        walk(dx, out_.size[0], [&](int x) {
                            const bool px = x - dx >= 0 && x - dx < out_.size[0];
                            const bool py = y - dy >= 0 && y - dy < out_.size[1];
                            const bool pz = z - dz >= 0 && z - dz < out_.size[2];
                            if (px) consider(x, y, z, nearest_[index(x - dx, y, z)]);
                            if (py) consider(x, y, z, nearest_[index(x, y - dy, z)]);
                            if (pz) consider(x, y, z, nearest_[index(x, y, z - dz)]);
                        });
                    });
                });
            }
        }
    }

    // Inside: a ray crosses the surface an odd number of times. Two of the three
    // axes have to agree, so an open mesh has no inside and a hit on an edge does
    // no harm.
    void sign() {
        std::vector<std::uint8_t> votes(out_.values.size(), 0);
        for (int axis = 0; axis < 3; ++axis) {
            const int u = (axis + 1) % 3;
            const int v = (axis + 2) % 3;
            const int columns = out_.size[static_cast<std::size_t>(u)];
            std::vector<std::vector<float>> hits(static_cast<std::size_t>(columns) * static_cast<std::size_t>(out_.size[static_cast<std::size_t>(v)]));
            for (const SimulationTriangle& t : triangles_) {
                const auto [u0, u1] = span(t, u, 0.0F);
                const auto [v0, v1] = span(t, v, 0.0F);
                const auto edge = [&](const Vec3& a, const Vec3& b, double pu, double pv) {
                    return (static_cast<double>(component(b, u)) - component(a, u)) * (pv - component(a, v)) -
                           (static_cast<double>(component(b, v)) - component(a, v)) * (pu - component(a, u));
                };
                for (int j = v0; j <= v1; ++j) {
                    for (int i = u0; i <= u1; ++i) {
                        // A hair off the samples: no ray runs along an edge of a box.
                        const double pu = component(out_.origin, u) + (i + 1.7e-4) * out_.cell;
                        const double pv = component(out_.origin, v) + (j + 2.3e-4) * out_.cell;
                        const double wa = edge(t.b, t.c, pu, pv);
                        const double wb = edge(t.c, t.a, pu, pv);
                        const double wc = edge(t.a, t.b, pu, pv);
                        const double area = wa + wb + wc;
                        if (area == 0.0 || !((wa >= 0 && wb >= 0 && wc >= 0) || (wa <= 0 && wb <= 0 && wc <= 0))) {
                            continue;
                        }
                        hits[static_cast<std::size_t>(j) * static_cast<std::size_t>(columns) + static_cast<std::size_t>(i)].push_back(
                            static_cast<float>((wa * component(t.a, axis) + wb * component(t.b, axis) + wc * component(t.c, axis)) / area));
                    }
                }
            }
            parallelFor(out_.size[static_cast<std::size_t>(v)], [&](int from, int to) {
                for (int j = from; j < to; ++j) {
                    for (int i = 0; i < columns; ++i) {
                        std::vector<float>& ray = hits[static_cast<std::size_t>(j) * static_cast<std::size_t>(columns) + static_cast<std::size_t>(i)];
                        std::sort(ray.begin(), ray.end());
                        std::size_t passed = 0;
                        for (int k = 0; k < out_.size[static_cast<std::size_t>(axis)]; ++k) {
                            const float here = component(out_.origin, axis) + static_cast<float>(k) * out_.cell;
                            while (passed < ray.size() && ray[passed] < here) {
                                ++passed;
                            }
                            // An odd number in all is a ray that slipped through a gap.
                            if (passed % 2 == 1 && ray.size() % 2 == 0) {
                                const int at[3] = {axis == 0 ? k : u == 0 ? i : j, axis == 1 ? k : u == 1 ? i : j, axis == 2 ? k : u == 2 ? i : j};
                                ++votes[index(at[0], at[1], at[2])];
                            }
                        }
                    }
                }
            }, 1);
        }
        for (std::size_t i = 0; i < votes.size(); ++i) {
            out_.values[i] = votes[i] >= 2 ? -out_.values[i] : out_.values[i];
        }
    }

    const std::vector<SimulationTriangle>& triangles_;
    SignedDistance& out_;
    std::vector<std::int32_t> nearest_;
};

} // namespace

SignedDistance SignedDistance::of(const std::vector<SimulationTriangle>& triangles, int resolution) {
    SignedDistance field;
    if (triangles.empty() || resolution < 2) {
        return field;
    }
    Vec3 low = triangles.front().a;
    Vec3 high = low;
    for (const SimulationTriangle& t : triangles) {
        for (const Vec3* p : {&t.a, &t.b, &t.c}) {
            low = {std::min(low.x, p->x), std::min(low.y, p->y), std::min(low.z, p->z)};
            high = {std::max(high.x, p->x), std::max(high.y, p->y), std::max(high.z, p->z)};
        }
    }
    const Vec3 extent = high - low;
    field.cell = std::max(std::max({extent.x, extent.y, extent.z}) / static_cast<float>(resolution - 1), 1e-6F);
    constexpr int Margin = 2;
    field.origin = low - Vec3{1.0F, 1.0F, 1.0F} * (field.cell * static_cast<float>(Margin));
    for (int axis = 0; axis < 3; ++axis) {
        field.size[static_cast<std::size_t>(axis)] = static_cast<int>(std::ceil(component(extent, axis) / field.cell)) + 1 + 2 * Margin;
    }
    field.values.assign(static_cast<std::size_t>(field.size[0]) * static_cast<std::size_t>(field.size[1]) * static_cast<std::size_t>(field.size[2]),
                        std::numeric_limits<float>::max());
    Builder(triangles, &field).run();
    return field;
}

float SignedDistance::at(const Vec3& point) const {
    const Vec3 local = (point - origin) * (1.0F / cell);
    float outside = 0.0F;
    int base[3];
    float part[3];
    for (int axis = 0; axis < 3; ++axis) {
        const float most = static_cast<float>(size[static_cast<std::size_t>(axis)] - 1);
        const float inside = std::clamp(component(local, axis), 0.0F, most);
        outside += (component(local, axis) - inside) * (component(local, axis) - inside);
        base[axis] = std::min(static_cast<int>(inside), size[static_cast<std::size_t>(axis)] - 2);
        part[axis] = inside - static_cast<float>(base[axis]);
    }
    float sum = 0.0F;
    for (int corner = 0; corner < 8; ++corner) {
        const int x = corner & 1;
        const int y = (corner >> 1) & 1;
        const int z = corner >> 2;
        const std::size_t i = static_cast<std::size_t>(base[0] + x) +
                              static_cast<std::size_t>(size[0]) * (static_cast<std::size_t>(base[1] + y) + static_cast<std::size_t>(size[1]) * static_cast<std::size_t>(base[2] + z));
        sum += values[i] * (x ? part[0] : 1.0F - part[0]) * (y ? part[1] : 1.0F - part[1]) * (z ? part[2] : 1.0F - part[2]);
    }
    return sum + std::sqrt(outside) * cell;
}
