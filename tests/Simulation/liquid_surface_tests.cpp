// The mesh of a liquid against the shape it was made of.

#include "LiquidRows.h"

#include <QGuiApplication>

#include <algorithm>
#include <cstdio>
#include <unordered_map>

using namespace simlab;

namespace {

Vec3 vertexOf(const std::vector<float>& stream, std::size_t i) { return {stream[i * 3], stream[i * 3 + 1], stream[i * 3 + 2]}; }

struct Measured {
    double volume = 0.0; // litres; positive: the triangles face outwards
    double area = 0.0;
    std::size_t open = 0;    // edges without a neighbour
    std::size_t facing = 0;  // triangles whose normals point the other way
    float shortest = 1e9F;   // normal
    float longest = 0.0F;
    bool whole = true;       // numbers and indices
};
Measured measured(const MeshData& mesh) {
    Measured out;
    std::unordered_map<std::uint64_t, int> edges;
    edges.reserve(mesh.indices.size());
    const std::size_t count = mesh.vertexCount();
    for (std::size_t t = 0; t + 2 < mesh.indices.size(); t += 3) {
        const std::uint32_t i[3] = {mesh.indices[t], mesh.indices[t + 1], mesh.indices[t + 2]};
        if (i[0] >= count || i[1] >= count || i[2] >= count) {
            out.whole = false;
            return out;
        }
        const Vec3 a = vertexOf(mesh.positions, i[0]);
        const Vec3 b = vertexOf(mesh.positions, i[1]);
        const Vec3 c = vertexOf(mesh.positions, i[2]);
        const Vec3 n = cross(b - a, c - a);
        out.volume += static_cast<double>(dot(a, cross(b, c))) / 6.0 * 1000.0;
        out.area += static_cast<double>(length(n)) * 0.5;
        const Vec3 shade = vertexOf(mesh.normals, i[0]) + vertexOf(mesh.normals, i[1]) + vertexOf(mesh.normals, i[2]);
        out.facing += dot(n, shade) < 0.0F ? 1 : 0;
        for (int e = 0; e < 3; ++e) {
            const std::uint64_t from = i[e];
            const std::uint64_t to = i[(e + 1) % 3];
            edges[from < to ? from << 32 | to : to << 32 | from] += from < to ? 1 : -1;
        }
    }
    for (const auto& [edge, sum] : edges) {
        out.open += sum != 0 ? 1 : 0;
    }
    for (std::size_t v = 0; v < count; ++v) {
        const float l = length(vertexOf(mesh.normals, v));
        out.shortest = std::min(out.shortest, l);
        out.longest = std::max(out.longest, l);
        out.whole = out.whole && std::isfinite(mesh.positions[v * 3] + mesh.positions[v * 3 + 1] + mesh.positions[v * 3 + 2]);
    }
    return out;
}
void checkMesh(const Measured& m, std::size_t triangles, const char* what) {
    check(m.whole && triangles > 0, QStringLiteral("%1: all numbers and indices are sound").arg(QLatin1String(what)));
    check(m.open == 0, QStringLiteral("%1: closed, %2 open edges").arg(QLatin1String(what)).arg(m.open));
    check(m.shortest > 0.999F && m.longest < 1.001F, QStringLiteral("%1: normals of length one").arg(QLatin1String(what)));
    check(m.facing * 200 < triangles, QStringLiteral("%1: normals and triangles face the same way, but for %2 of %3").arg(QLatin1String(what)).arg(m.facing).arg(triangles));
}

// Two cubes agree on every side they share, whatever the corners.
void testCubes(Lab&) {
    const std::vector<std::uint32_t> table = LiquidMesher::cubes();
    constexpr int N = 24;
    std::uint32_t random = 1;
    std::vector<int> inside((N + 1) * (N + 1) * (N + 1), 0);
    const auto cell = [](int x, int y, int z) { return static_cast<std::size_t>(x + (N + 1) * (y + (N + 1) * z)); };
    for (int z = 1; z < N; ++z) {
        for (int y = 1; y < N; ++y) {
            for (int x = 1; x < N; ++x) {
                random = random * 747796405U + 2891336453U;
                inside[cell(x, y, z)] = static_cast<int>(random >> 31U);
            }
        }
    }
    std::unordered_map<std::uint64_t, int> edges;
    std::uint32_t most = 0;
    std::vector<bool> met(256, false);
    for (int z = 0; z < N; ++z) {
        for (int y = 0; y < N; ++y) {
            for (int x = 0; x < N; ++x) {
                std::uint32_t corners = 0;
                for (int c = 0; c < 8; ++c) {
                    corners |= static_cast<std::uint32_t>(inside[cell(x + (c & 1), y + (c >> 1 & 1), z + (c >> 2))]) << c;
                }
                met[corners] = true;
                const std::uint32_t* row = &table[corners * 8];
                most = std::max(most, row[0]);
                std::uint64_t ids[3];
                for (std::uint32_t k = 0; k < row[0] * 3; ++k) {
                    const int edge = static_cast<int>(row[1 + k / 8] >> (k % 8 * 4) & 15U);
                    int at[3] = {x, y, z};
                    at[(edge / 4 + 1) % 3] += edge & 1;
                    at[(edge / 4 + 2) % 3] += edge >> 1 & 1;
                    int other[3] = {at[0], at[1], at[2]};
                    ++other[edge / 4];
                    check(inside[cell(at[0], at[1], at[2])] != inside[cell(other[0], other[1], other[2])], "a vertex lies where the surface crosses");
                    ids[k % 3] = cell(at[0], at[1], at[2]) * 3 + static_cast<std::uint64_t>(edge / 4);
                    if (k % 3 == 2) {
                        for (int e = 0; e < 3; ++e) {
                            const std::uint64_t a = ids[e];
                            const std::uint64_t b = ids[(e + 1) % 3];
                            edges[a < b ? a << 32 | b : b << 32 | a] += a < b ? 1 : -1;
                        }
                    }
                }
            }
        }
    }
    check(std::all_of(met.begin(), met.end(), [](bool m) { return m; }), "every case was met");
    check(std::all_of(edges.begin(), edges.end(), [](const auto& e) { return e.second == 0; }), "the cubes make a closed surface of noise");
    check(most <= 18, QStringLiteral("a cube has %1 triangles at most").arg(most));
}

void testBall(Lab& lab) {
    for (const int detail : {1, 2}) {
        SimulationRow solver = liquidSolver({0.64F, 0.64F, 0.64F}, 0.01F);
        set(solver, LiquidSolverValues::Gravity, {0.0F, 0.0F, 0.0F});
        const Vec3 middle{0.0F, 0.32F, 0.0F};
        const SimulationMoment moment = liquidOf({solver, liquidSource(LiquidShape::Sphere, middle, {0.4F, 0.4F, 0.4F}, false, {0.0F, 1.0F, 0.0F})});
        SimulationState state;
        lab.run([&](int) { return moment; }, 1, &state);
        const std::shared_ptr<const MovingMesh> surface = lab.surface(state, solver, liquidSurface(detail));
        require(surface->mesh != nullptr, "there is a surface");
        const Measured m = measured(*surface->mesh);
        const double volume = 4.0 / 3.0 * 3.14159265 * 0.008 * 1000.0;
        const double area = 4.0 * 3.14159265 * 0.04;
        double off = 0.0;
        double turned = 1.0;
        double speed = 0.0;
        const Vec3 now = middle + Vec3{0.0F, 1.0F / 24.0F, 0.0F};
        for (std::size_t v = 0; v < surface->mesh->vertexCount(); ++v) {
            const Vec3 out = vertexOf(surface->mesh->positions, v) - now;
            off = std::max(off, std::abs(static_cast<double>(length(out)) - 0.2));
            turned = std::min(turned, static_cast<double>(dot(normalized(out), vertexOf(surface->mesh->normals, v))));
            speed = std::max(speed, static_cast<double>(length(vertexOf(surface->velocities, v) - Vec3{0.0F, 1.0F, 0.0F})));
        }
        std::printf("ball, detail %d: %zu triangles, volume %+.2f %%, area %+.2f %%, off by %.2f mm of voxels of 20 mm, normals within %.1f degrees, speed off by %.4f m/s\n", detail,
                    surface->mesh->triangleCount(), (m.volume / volume - 1.0) * 100.0, (m.area / area - 1.0) * 100.0, off * 1000.0, std::acos(std::min(turned, 1.0)) * 57.2958, speed);
        checkMesh(m, surface->mesh->triangleCount(), "ball");
        check(std::abs(m.volume / volume - 1.0) < 0.02, "a ball has its volume");
        check(std::abs(m.area / area - 1.0) < 0.03, "and its surface");
        check(off < 0.006, "it is round to a third of a voxel");
        check(turned > 0.95, "its normals point outwards");
        check(speed < 0.02, "it moves as the liquid does");
        const Vec3 moved = vertexOf(surface->next->positions, 0) - vertexOf(surface->mesh->positions, 0);
        check(length(moved - Vec3{0.0F, 1.0F / 24.0F, 0.0F}) < 0.001F, "the next one is where it will be");
        lab.drop(state);
    }
}

// In a box: up to the walls exactly, flat on top. With a narrow band the same.
void testPool(Lab& lab) {
    double volumes[2] = {};
    for (const int banded : {0, 1}) {
        SimulationRow solver = liquidSolver({0.8F, 0.8F, 0.8F}, 0.01F);
        solver.values[LiquidSolverValues::Band] = banded ? 4.0F : 0.0F;
        const SimulationMoment moment = liquidOf({solver, liquidSource(LiquidShape::Box, {0.0F, 0.25F, 0.0F}, {0.8F, 0.5F, 0.8F})});
        SimulationState state;
        lab.run([&](int) { return moment; }, 24, &state);
        const std::shared_ptr<const MovingMesh> surface = lab.surface(state, solver, liquidSurface(2));
        require(surface->mesh != nullptr, "there is a surface");
        const Measured m = measured(*surface->mesh);
        const Vec3 low = surface->mesh->boundsMin;
        const Vec3 high = surface->mesh->boundsMax;
        double least = 1.0;
        for (std::size_t v = 0; v < surface->mesh->vertexCount(); ++v) { // away from the walls
            const Vec3 p = vertexOf(surface->mesh->positions, v);
            if (std::abs(p.x) < 0.35F && std::abs(p.z) < 0.35F && p.y > 0.1F) {
                least = std::min(least, static_cast<double>(p.y));
            }
        }
        volumes[banded] = m.volume;
        std::printf("pool, band %d: %zu triangles, volume %+.2f %%, from %.4f %.4f %.4f to %.4f %.4f %.4f, its top from %.4f on\n", banded * 4, surface->mesh->triangleCount(),
                    (m.volume / 320.0 - 1.0) * 100.0, static_cast<double>(low.x), static_cast<double>(low.y), static_cast<double>(low.z), static_cast<double>(high.x), static_cast<double>(high.y),
                    static_cast<double>(high.z), least);
        checkMesh(m, surface->mesh->triangleCount(), "pool");
        check(std::abs(m.volume / 320.0 - 1.0) < 0.015, "a pool has its volume");
        check(std::abs(low.x + 0.4F) < 1e-4F && std::abs(high.x - 0.4F) < 1e-4F && std::abs(low.y) < 1e-4F && std::abs(low.z + 0.4F) < 1e-4F && std::abs(high.z - 0.4F) < 1e-4F,
              "it ends at the walls");
        check(least > 0.49 && high.y < 0.51F, "and is flat");
        lab.drop(state);
    }
    check(std::abs(volumes[1] / volumes[0] - 1.0) < 0.01, "a narrow band looks the same");
}

// The share of the liquid that lies in cells with more than twice what fits: it seems lost.
double crowdedOf(const Lab::Liquid& liquid) {
    std::vector<int> count(liquid.level.size(), 0);
    for (const Vec3& p : liquid.places) {
        const Vec3 at = (p - liquid.grid.origin) * (1.0F / liquid.grid.voxel);
        ++count[liquid.cell(static_cast<int>(at.x), static_cast<int>(at.y), static_cast<int>(at.z))];
    }
    double excess = 0.0;
    for (const int n : count) {
        excess += std::max(n - 16, 0);
    }
    return excess / static_cast<double>(std::max<std::size_t>(liquid.places.size(), 1));
}

// Wild: whatever happens the mesh stays closed, and it holds what there is.
void testDam(Lab& lab) {
    for (const float band : {0.0F, 4.0F}) {
        SimulationRow solver = liquidSolver({1.6F, 0.8F, 0.4F}, 0.01F);
        solver.values[LiquidSolverValues::Band] = band;
        const SimulationMoment moment = liquidOf({solver, liquidSource(LiquidShape::Box, {-0.6F, 0.3F, 0.0F}, {0.4F, 0.6F, 0.4F})});
        SimulationState state;
        for (const int frame : {6, 12, 24, 60}) {
            lab.run([&](int) { return moment; }, frame, &state, 1, state.step);
            const std::shared_ptr<const MovingMesh> surface = lab.surface(state, solver, liquidSurface(2));
            const Measured m = measured(*surface->mesh);
            const double crowded = crowdedOf(lab.liquid(state));
            std::printf("dam, band %.0f, frame %d: %zu triangles, volume %+.2f %%, %.2f %% crowded together\n", static_cast<double>(band), frame, surface->mesh->triangleCount(),
                        (m.volume / 96.0 - 1.0) * 100.0, crowded * 100.0);
            check(crowded < 0.02, "what hits a wall is not pressed into it");
            checkMesh(m, surface->mesh->triangleCount(), "dam");
            check(std::abs(m.volume / 96.0 - 1.0) < 0.08, "a breaking dam holds about what there is");
            const Vec3 low = surface->mesh->boundsMin;
            const Vec3 high = surface->mesh->boundsMax;
            check(low.x > -0.8001F && high.x < 0.8001F && low.y > -0.0001F && high.y < 0.8001F && low.z > -0.2001F && high.z < 0.2001F, "within its walls");
        }
        const MeshHandle once = lab.surface(state, solver, liquidSurface(2))->mesh;
        const MeshHandle again = lab.surface(state, solver, liquidSurface(2))->mesh;
        check(once->positions == again->positions && once->indices == again->indices, "twice the same bits");
        lab.drop(state);
    }
    const SimulationMoment none = liquidOf({liquidSolver({0.4F, 0.4F, 0.4F}, 0.01F)});
    SimulationState state;
    lab.run([&](int) { return none; }, 1, &state);
    check(lab.surface(state, none.rows[0], liquidSurface(1))->mesh == nullptr, "without a drop there is no surface");
    lab.drop(state);
}

void measure(Lab& lab) {
    for (const float separation : {0.0125F, 0.0075F}) {
        SimulationRow solver = liquidSolver({4.0F, 2.0F, 2.0F}, separation);
        solver.values[LiquidSolverValues::Band] = 4.0F;
        const SimulationMoment moment = liquidOf({solver, liquidSource(LiquidShape::Box, {-1.0F, 0.75F, 0.0F}, {2.0F, 1.5F, 2.0F})});
        SimulationState state;
        lab.run([&](int) { return moment; }, 12, &state);
        for (const int detail : {1, 2}) {
            double ms = 0.0;
            lab.surface(state, solver, liquidSurface(detail));
            const std::shared_ptr<const MovingMesh> surface = lab.surface(state, solver, liquidSurface(detail), &ms);
            std::printf("time: %.2f M particles, detail %d: %.2f M triangles in %.1f ms\n", state.liquid.report(UINT64_MAX).particles * 1e-6, detail, static_cast<double>(surface->mesh->triangleCount()) * 1e-6, ms);
        }
        lab.drop(state);
    }
}

} // namespace

// "--time": how long it takes.
int main(int argc, char** argv) {
    QGuiApplication app(argc, argv);
    Lab lab;
    if (argc > 1) {
        measure(lab);
        return 0;
    }
    testCubes(lab);
    testBall(lab);
    testPool(lab);
    testDam(lab);
    return finish("liquid_surface_tests");
}
