// Liquids against what mechanics says, and against a solver on the CPU.

#include "LiquidRows.h"

#include "backend/Simulation/SimulationFile.h"

#include <QGuiApplication>

#include <algorithm>
#include <cstdio>
#include <numeric>

using namespace simlab;

namespace {

constexpr double Frame = 1.0 / 24.0;

Vec3 middleOf(const std::vector<Vec3>& points) {
    double sum[3] = {};
    for (const Vec3& p : points) {
        sum[0] += p.x;
        sum[1] += p.y;
        sum[2] += p.z;
    }
    const double n = std::max<double>(1.0, static_cast<double>(points.size()));
    return {static_cast<float>(sum[0] / n), static_cast<float>(sum[1] / n), static_cast<float>(sum[2] / n)};
}
double fastest(const std::vector<Vec3>& velocities) {
    double most = 0.0;
    for (const Vec3& v : velocities) {
        most = std::max(most, static_cast<double>(length(v)));
    }
    return most;
}
// Litres inside the level, a cell by how far it reaches in.
double volumeOf(const Lab::Liquid& liquid) {
    double cells = 0.0;
    for (const float d : liquid.level) {
        cells += std::clamp(0.5 - static_cast<double>(d), 0.0, 1.0);
    }
    return cells * std::pow(static_cast<double>(liquid.grid.voxel), 3.0) * 1000.0;
}
// How many particles there are deep inside, 1 = as many as there should be: the liquid
// takes up 1 / this of the room it began with.
double densityOf(const Lab::Liquid& liquid, float separation) {
    std::vector<float> weight(liquid.level.size(), 0.0F);
    const float each = std::pow(separation / liquid.grid.voxel, 3.0F);
    for (const Vec3& p : liquid.places) {
        const Vec3 at = (p - liquid.grid.origin) * (1.0F / liquid.grid.voxel);
        weight[liquid.cell(static_cast<int>(at.x), static_cast<int>(at.y), static_cast<int>(at.z))] += each;
    }
    double sum = 0.0;
    double cells = 0.0;
    const int* s = liquid.grid.size;
    for (int z = 0; z < s[2]; ++z) {
        for (int y = 0; y < s[1]; ++y) {
            for (int x = 0; x < s[0]; ++x) {
                if (liquid.level[liquid.cell(x, y, z)] < -1.5F) {
                    sum += static_cast<double>(weight[liquid.cell(x, y, z)]);
                    cells += 1.0;
                }
            }
        }
    }
    return cells > 0.0 ? sum / cells : 0.0;
}
// How much flows out of a cell with liquid, as a share of the speeds there.
double divergenceOf(const Lab::Liquid& liquid, const SimulationRow& solver) {
    const std::array<std::int32_t, 3> inner = liquidCellsOf(solver.values, liquid.grid.voxel);
    const std::size_t n = liquid.level.size();
    double worst = 0.0;
    const int* s = liquid.grid.size;
    for (int z = 1; z + 1 < s[2]; ++z) {
        for (int y = 1; y + 1 < s[1]; ++y) {
            for (int x = 1; x + 1 < s[0]; ++x) {
                const std::size_t c = liquid.cell(x, y, z);
                if (liquid.level[c] >= 0.0F) {
                    continue;
                }
                // Nothing goes through the walls.
                const auto face = [&](std::size_t part, std::size_t cell, int place) { return place >= inner[part] ? 0.0 : static_cast<double>(liquid.flow[part * n + cell]); };
                const double out = face(0, liquid.cell(x + 1, y, z), x + 1) - liquid.flow[c] + face(1, liquid.cell(x, y + 1, z), y + 1) - liquid.flow[n + c] + face(2, liquid.cell(x, y, z + 1), z + 1) -
                                   liquid.flow[2 * n + c];
                worst = std::max(worst, std::abs(out));
            }
        }
    }
    return worst;
}

// A drop falls as y0 - g t^2 / 2, whatever the pressure thinks of it.
int partsOf(const SimulationMoment& moment, const SimulationState& state) {
    return LiquidSolver::partsOf(SimulationStepper(*std::make_unique<SceneAssetCache>(), {}).step({}, moment, nullptr, 1.0F, nullptr), state.liquid.grid, Frame);
}

void testFreeFall(Lab& lab) {
    const SimulationMoment moment = liquidOf({liquidSolver({1.0F, 2.0F, 1.0F}, 0.02F), liquidSource(LiquidShape::Sphere, {0.0F, 1.6F, 0.0F}, {0.4F, 0.4F, 0.4F})});
    for (const int frames : {4, 8, 11}) {
        SimulationState state;
        lab.run([&](int) { return moment; }, frames, &state);
        const Lab::Liquid liquid = lab.liquid(state);
        const double t = frames * Frame;
        const double speed = G * (t - 0.5 * Frame / partsOf(moment, state)); // that of the middle of the last part
        const double wanted = 1.6 - 0.5 * G * t * t;
        const Vec3 middle = middleOf(liquid.places);
        std::printf("free fall: %d particles, after %.3f s at %.4f m, wanted %.4f m, speed %.3f, wanted %.3f; %u rounds\n", static_cast<int>(liquid.places.size()), t, middle.y, wanted,
                    -middleOf(liquid.velocities).y, speed, liquid.report.rounds);
        check(liquid.places.size() > 3500 && liquid.places.size() < 4900, "a sphere of 33.5 l has 4189 particles of 8 ml");
        check(std::abs(middle.y - wanted) < 0.004, "a drop falls as Galileo says");
        check(std::abs(middleOf(liquid.velocities).y + speed) < 0.01, "and as fast");
        check(std::abs(middle.x) < 0.003 && std::abs(middle.z) < 0.003, "straight down");
        lab.drop(state);
    }
}

// Water in a box stays where it is.
void testStillWater(Lab& lab) {
    const SimulationMoment moment = liquidOf({liquidSolver({0.96F, 0.96F, 0.96F}, 0.02F), liquidSource(LiquidShape::Box, {0.0F, 0.24F, 0.0F}, {2.0F, 0.48F, 2.0F})});
    SimulationState state;
    lab.run([&](int) { return moment; }, 1, &state);
    const Lab::Liquid first = lab.liquid(state);
    lab.drop(state);
    lab.run([&](int) { return moment; }, 48, &state);
    const Lab::Liquid liquid = lab.liquid(state);
    lab.drop(state);
    std::printf("still water: %d particles, volume %.2f l then %.2f l, middle %.4f m then %.4f m, fastest %.3f m/s, divergence %.5f m/s, %u rounds\n",
                static_cast<int>(liquid.places.size()), volumeOf(first), volumeOf(liquid), middleOf(first.places).y, middleOf(liquid.places).y, fastest(liquid.velocities),
                divergenceOf(liquid, moment.rows[0]), liquid.report.rounds);
    check(liquid.report.lost == 0 && liquid.places.size() == first.places.size(), "nothing gets lost");
    check(std::abs(middleOf(liquid.places).y - 0.24) < 0.006, "still water stays");
    check(fastest(liquid.velocities) < 0.3, "and is still");
}

// It falls over, hits the far wall and comes to rest: all the time as much as there was.
void testDam(Lab& lab) {
    for (const float band : {0.0F, 4.0F}) {
        SimulationRow solver = liquidSolver({1.6F, 1.0F, 0.64F}, 0.0125F);
        solver.values[LiquidSolverValues::Band] = band;
        const SimulationMoment moment = liquidOf({solver, liquidSource(LiquidShape::Box, {-0.55F, 0.3F, 0.0F}, {0.5F, 0.6F, 0.64F})});
        SimulationState state;
        const auto at = [&](int) { return moment; };
        for (const int frames : {12, 48, 144}) {
            lab.run(at, frames, &state, 1, state.step);
            const Lab::Liquid liquid = lab.liquid(state);
            const double poured = liquid.report.poured * std::pow(0.0125, 3.0) * 1000.0;
            const double drift = volumeOf(liquid) / poured - 1.0;
            const double density = densityOf(liquid, 0.0125F);
            std::printf("dam, band %.0f, frame %d: %d particles, volume %+.2f %%, density inside %.4f, fastest %.2f m/s, divergence %.4f, %u rounds, held %u of %u\n", static_cast<double>(band), frames,
                        static_cast<int>(liquid.places.size()), drift * 100.0, density, fastest(liquid.velocities), divergenceOf(liquid, solver), liquid.report.rounds, liquid.report.held,
                        liquid.report.poured);
            check(liquid.report.lost == 0, "there is room for all of it");
            check(divergenceOf(liquid, solver) < 0.005, "nothing is squeezed");
            if (band == 0.0F) {
                check(liquid.places.size() == liquid.report.poured, "no particle comes or goes");
                check(std::abs(density - 1.0) < 0.015, "and they stay as far apart as they were: the volume drifts by less than 1.5 %");
            } else {
                check(std::abs(static_cast<double>(liquid.report.held) / liquid.report.poured - 1.0) < 0.03, "a narrow band weighs as much as was poured");
            }
            if (frames == 144) {
                check(std::abs(drift) < 0.015, "at rest it takes up the room it had: less than 1.5 % of drift");
            }
        }
        lab.drop(state);
    }
}

// A splash has more surface than the pool it was: a narrow band begins with little room and
// makes more before it is needed.
void testRoom(Lab& lab) {
    SimulationRow solver = liquidSolver({1.6F, 1.0F, 0.64F}, 0.0125F);
    solver.values[LiquidSolverValues::Band] = 4.0F;
    const SimulationMoment moment = liquidOf({solver, liquidSource(LiquidShape::Box, {-0.55F, 0.3F, 0.0F}, {0.5F, 0.6F, 0.64F})});
    SimulationState state;
    lab.spare = 0.5F; // enough for the block, not for what the splash becomes
    lab.run([&](int) { return moment; }, 1, &state, 1, state.step);
    lab.spare = state.liquid.spare = 1.0F;
    const std::int32_t first = state.liquid.room;
    lab.run([&](int) { return moment; }, 60, &state, 1, state.step);
    const LiquidState::Report report = state.liquid.report(UINT64_MAX);
    std::printf("room: for %d particles, then for %d; there are %u, %u lost\n", first, state.liquid.room, report.particles, report.lost);
    check(state.liquid.room > first && report.lost == 0 && report.particles > static_cast<std::uint32_t>(first) / 2, "it grows and loses nothing");
    lab.drop(state);
    // Of a large pool the band takes a fraction of the memory for all of it.
    SimulationStep::Liquid pool;
    pool.solver = solver.values;
    pool.room = 8.0 * 2.0 * 8.0;
    pool.skin = 2.0 * (16.0 + 16.0 + 64.0);
    const SimulationGrid grid = liquidGridOf(moment, 1);
    SimulationGrid large = grid;
    std::fill(large.size, large.size + 3, 512);
    const double banded = LiquidSolver::roomOf(pool, large, 1.0F);
    pool.solver[LiquidSolverValues::Band] = 0.0F;
    const double full = LiquidSolver::roomOf(pool, large, 1.0F);
    std::printf("room: a pool of 128 m3 takes %.1f %% of the particles with a band\n", banded / full * 100.0);
    check(banded < 0.3 * full, "more than 70 % less for a large pool");
}

// The deepest any particle is inside of what `outside` measures, metres.
template <typename Outside>
double deepest(const Lab::Liquid& liquid, Outside outside) {
    double worst = 0.0;
    for (const Vec3& p : liquid.places) {
        worst = std::max(worst, -static_cast<double>(outside(p)));
    }
    return worst;
}
SimulationRow liquidCollider(std::shared_ptr<const SceneRecipe> geometry, float friction = 0.0F) {
    SimulationRow row = rowOf(SimulationOp::LiquidCollision, VolumeCollisionValues::Count);
    set(row, 0, {0.0F, friction, 1.0F});
    row.geometry = std::move(geometry);
    return row;
}
std::shared_ptr<const SceneRecipe> ball(Vec3 place, float size) {
    return meshRecipe([&](std::vector<float>& v) {
        v[SceneValues::MeshSource] = 3.0F; // a sphere of 1 m
        v[SceneValues::TranslateX] = place.x;
        v[SceneValues::TranslateY] = place.y;
        v[SceneValues::TranslateX + 2] = place.z;
        v[SceneValues::UniformScale] = size;
    });
}

// Water hits a ball that stands still, and one that goes through it.
void testObstacles(Lab& lab) {
    const SimulationRow solver = liquidSolver({1.6F, 1.0F, 0.64F}, 0.0125F);
    const SimulationRow water = liquidSource(LiquidShape::Box, {-0.55F, 0.3F, 0.0F}, {0.5F, 0.6F, 0.64F});
    for (const bool moves : {false, true}) {
        const auto placeAt = [&](int frame) { return moves ? Vec3{0.5F - 0.04F * static_cast<float>(frame), 0.2F, 0.0F} : Vec3{0.1F, 0.2F, 0.0F}; };
        SimulationState state;
        const auto at = [&](int frame) { return liquidOf({solver, water, liquidCollider(ball(placeAt(frame), 0.3F))}); };
        double worst = 0.0;
        double nearby = 1e9;
        for (const int frames : {6, 12, 18, 24}) {
            lab.run(at, frames, &state, 1, state.step);
            const Lab::Liquid liquid = lab.liquid(state);
            const Vec3 middle = placeAt(frames);
            const auto outside = [&](const Vec3& p) { return length(p - middle) - 0.15F; };
            worst = std::max(worst, deepest(liquid, outside));
            for (const Vec3& p : liquid.places) {
                nearby = std::min(nearby, static_cast<double>(outside(p)));
            }
            check(liquid.report.lost == 0 && liquid.places.size() == liquid.report.poured, "none vanishes in a closed box");
        }
        std::printf("%s ball: a particle gets %.2f mm into it, of voxels of 25 mm; the nearest %.2f mm away\n", moves ? "moving" : "standing", worst * 1000.0, nearby * 1000.0);
        check(worst < 0.006, "nothing gets into a ball");
        check(nearby < 0.005, "and the water touched it");
        lab.drop(state);
    }
}

// Honey stands where water runs; how much is in between falls in between.
void testViscosity(Lab& lab) {
    double before = 0.0;
    for (const float viscosity : {0.0F, 20.0F, 400.0F, 8000.0F}) {
        SimulationRow solver = liquidSolver({1.6F, 1.0F, 0.64F}, 0.0125F);
        solver.values[LiquidSolverValues::Viscosity] = viscosity;
        solver.values[LiquidSolverValues::Flip] = viscosity > 0.0F ? 0.0F : 0.95F;
        const SimulationMoment moment = liquidOf({solver, liquidSource(LiquidShape::Box, {-0.55F, 0.3F, 0.0F}, {0.5F, 0.6F, 0.64F})});
        SimulationState state;
        const double ms = lab.run([&](int) { return moment; }, 10, &state);
        const Lab::Liquid liquid = lab.liquid(state);
        const double height = static_cast<double>(middleOf(liquid.places).y);
        std::printf("viscosity %.0f Pa s: middle at %.3f m after 10 frames, fastest %.2f m/s, %.1f ms\n", static_cast<double>(viscosity), height, fastest(liquid.velocities), ms);
        check(height > before + 0.02, "the thicker, the longer it stands");
        before = height;
        lab.drop(state);
    }
    check(before > 0.28, "8000 Pa s hardly runs in 0.4 s");
}

// Without weight a cube becomes a ball.
void testTension(Lab& lab) {
    SimulationRow solver = liquidSolver({0.32F, 0.32F, 0.32F}, 0.005F);
    set(solver, LiquidSolverValues::Gravity, {0.0F, 0.0F, 0.0F});
    solver.values[LiquidSolverValues::Tension] = 2.0F;
    solver.values[LiquidSolverValues::Viscosity] = 5.0F;
    const SimulationMoment moment = liquidOf({solver, liquidSource(LiquidShape::Box, {0.0F, 0.16F, 0.0F}, {0.12F, 0.12F, 0.12F})});
    SimulationState state;
    // As far from the middle as this share of the particles is at most.
    const auto radii = [](const Lab::Liquid& liquid) {
        std::vector<double> far;
        for (const Vec3& p : liquid.places) {
            far.push_back(static_cast<double>(length(p - middleOf(liquid.places))));
        }
        std::sort(far.begin(), far.end());
        return std::pair(far[far.size() / 2], far[far.size() * 99 / 100]);
    };
    lab.run([&](int) { return moment; }, 1, &state);
    const auto cube = radii(lab.liquid(state));
    lab.run([&](int) { return moment; }, 36, &state, 1, state.step);
    const auto drop = radii(lab.liquid(state));
    const double radius = std::cbrt(0.12 * 0.12 * 0.12 * 3.0 / (4.0 * 3.14159265)); // of a ball as large
    std::printf("surface tension: 50 and 99 %% of a cube within %.1f and %.1f mm, after 1.5 s within %.1f and %.1f mm; of a ball within %.1f and %.1f mm\n", cube.first * 1000.0,
                cube.second * 1000.0, drop.first * 1000.0, drop.second * 1000.0, radius * std::cbrt(0.5) * 1000.0, radius * std::cbrt(0.99) * 1000.0);
    check(cube.second > 1.15 * radius, "it began as a cube");
    check(std::abs(drop.first - radius * std::cbrt(0.5)) < 0.001 && std::abs(drop.second - radius) < 0.004, "and is a ball");
    lab.drop(state);
}

// What a nozzle pours comes to its section times its speed; open sides let it out.
void testPouring(Lab& lab) {
    SimulationRow solver = liquidSolver({1.0F, 1.0F, 1.0F}, 0.0125F);
    const SimulationMoment moment = liquidOf({solver, liquidSource(LiquidShape::Nozzle, {0.0F, 0.8F, 0.0F}, {0.16F, 0.08F, 0.16F}, true, {0.0F, -1.5F, 0.0F})});
    SimulationState state;
    lab.run([&](int) { return moment; }, 24, &state);
    const Lab::Liquid liquid = lab.liquid(state);
    const double litres = static_cast<double>(liquid.places.size()) * std::pow(0.0125, 3.0) * 1000.0;
    const double wanted = 3.14159265 * 0.08 * 0.08 * (1.5 * 1.0 + 0.08) * 1000.0;
    std::printf("a nozzle pours %.2f l in a second, its section times its speed is %.2f l; room for %d, %u lost\n", litres, wanted, state.liquid.room, liquid.report.lost);
    check(liquid.report.lost == 0, "the room grows with it");
    check(litres > 0.95 * wanted && litres < 1.2 * wanted, "a nozzle pours what it should; its own weight pulls a bit more out of it");
    lab.drop(state);

    solver.values[LiquidSolverValues::Walls] = static_cast<float>(LiquidWalls::Floor);
    const SimulationMoment open = liquidOf({solver, liquidSource(LiquidShape::Box, {0.0F, 0.2F, 0.0F}, {0.6F, 0.4F, 0.6F})});
    lab.run([&](int) { return open; }, 72, &state);
    const Lab::Liquid left = lab.liquid(state);
    std::printf("open sides: %d of 73728 particles after 3 s, the lowest at %.4f m\n", static_cast<int>(left.places.size()),
                static_cast<double>(std::min_element(left.places.begin(), left.places.end(), [](const Vec3& a, const Vec3& b) { return a.y < b.y; })->y));
    check(left.places.size() < 40000 && left.report.poured == left.places.size(), "it runs off a floor without walls, and that is counted");
    lab.drop(state);
}

// The same steps give the same particles, bit by bit, in whatever order they lie.
void testSameBits(Lab& lab) {
    const SimulationMoment moment = liquidOf({liquidSolver({1.0F, 1.0F, 0.64F}, 0.0125F), liquidSource(LiquidShape::Box, {-0.3F, 0.3F, 0.0F}, {0.4F, 0.6F, 0.64F})});
    std::vector<std::array<float, 3>> runs[2];
    for (auto& run : runs) {
        SimulationState state;
        lab.run([&](int) { return moment; }, 24, &state);
        for (const Vec3& p : lab.liquid(state).places) {
            run.push_back({p.x, p.y, p.z});
        }
        std::sort(run.begin(), run.end());
        lab.drop(state);
    }
    check(!runs[0].empty() && runs[0] == runs[1], "a liquid is the same twice, bit by bit");
}

// A dam breaks: spray flies as thrown things do, foam lies on the water, bubbles are in it.
void testWhitewater(Lab& lab) {
    using namespace WhitewaterValues;
    constexpr int Room = 200000;
    SimulationRow white = rowOf(SimulationOp::Whitewater, WhitewaterValues::Count);
    set(white, Amount, {8.0F, 1.0F, 1.0F, 1.0F, 12.0F, 20.0F, 1.5F, 0.5F, 3.0F, static_cast<float>(Room), 5.0F, 0.2F, 0.0F, 2.0F, 7.0F});
    const auto scene = [&](Vec3 size, float bounce) {
        SimulationRow solver = liquidSolver({1.6F, 1.0F, 0.64F}, 0.0125F);
        solver.values[LiquidSolverValues::Walls] = 1.0F;
        SimulationMoment moment = liquidOf({solver, liquidSource(LiquidShape::Box, {-0.8F + size.x * 0.5F, size.y * 0.5F, 0.0F}, size)});
        moment.rows.push_back(white);
        moment.rows.back().values[Amount] = bounce;
        SimulationMoment::System system;
        system.emitter = static_cast<std::int32_t>(moment.rows.size()) - 1;
        moment.systems.push_back(system);
        return moment;
    };
    const auto alive = [](const Particle& p) { return p.life > 0.0F && p.age < p.life; };
    {
        const SimulationMoment still = scene({1.6F, 0.4F, 0.64F}, 8.0F);
        SimulationState state;
        lab.run([&](int) { return still; }, 24, &state);
        const std::vector<Particle> crowd = lab.particles(state);
        check(std::none_of(crowd.begin(), crowd.end(), alive), "still water has no foam");
        lab.drop(state);
    }
    const SimulationMoment dam = scene({0.5F, 0.7F, 0.64F}, 8.0F);
    const auto at = [&](int) { return dam; };
    std::vector<std::array<float, 3>> runs[2];
    for (auto& run : runs) {
        SimulationState state;
        lab.run(at, 15, &state, 1);
        const std::vector<Vec3> parents = lab.liquid(state).places; // particles go first: born of the liquid as the step finds it
        lab.run(at, 16, &state, 1, 15);
        const std::vector<Particle> before = lab.particles(state);
        const Lab::Liquid liquid = lab.liquid(state);
        lab.run(at, 17, &state, 1, 16);
        const std::vector<Particle> after = lab.particles(state);
        lab.drop(state);
        int spray = 0;
        int foam = 0;
        int bubbles = 0;
        int flown = 0;
        double worst = 0.0;
        int outside = 0;
        int born = 0;
        int astray = 0;
        for (std::size_t i = 0; i < before.size(); ++i) {
            const Particle& p = before[i];
            if (!alive(p)) {
                continue;
            }
            run.push_back({p.x, p.y, p.z});
            const float h = liquid.grid.voxel;
            const int x = static_cast<int>(std::floor((p.x - liquid.grid.origin.x) / h));
            const int y = static_cast<int>(std::floor((p.y - liquid.grid.origin.y) / h));
            const int z = static_cast<int>(std::floor((p.z - liquid.grid.origin.z) / h));
            outside += x < -1 || y < -1 || z < -1 || p.x > 0.8F + h || p.z > 0.32F + h ? 1 : 0;
            if (p.age < 0.01F) { // not far from the liquid that gave it off
                float nearest = 1e9F;
                for (const Vec3& q : parents) {
                    nearest = std::min(nearest, length(Vec3{p.x, p.y, p.z} - q));
                }
                ++born;
                astray += nearest > 5.0F * h + p.age * length(Vec3{p.vx, p.vy, p.vz}) ? 1 : 0;
            }
            const bool in = x >= 0 && y >= 0 && z >= 0 && x < liquid.grid.size[0] && y < liquid.grid.size[1] && z < liquid.grid.size[2];
            const float level = in ? liquid.level[liquid.cell(x, y, z)] : 1000.0F;
            (level > 1.0F ? spray : level < -1.5F ? bubbles : foam) += 1;
            const Particle& q = after[i];
            const bool same = p.life == q.life && q.age > p.age;
            const bool free = std::abs(p.x) < 0.6F && std::abs(p.z) < 0.2F && p.y > 0.3F;
            if (same && level > 900.0F && free && p.age > 0.0F) { // nothing but air round it
                ++flown;
                worst = std::max(worst, static_cast<double>(std::max({std::abs(q.vy - p.vy + G / 24.0F), std::abs(q.vx - p.vx), std::abs(q.vz - p.vz)})));
            }
        }
        std::printf("whitewater: %d spray, %d foam, %d bubbles; %d of them in the air, off by %.5f m/s in a frame\n", spray, foam, bubbles, flown, worst);
        check(spray > 200 && foam > 500 && bubbles > 20, "a wave that breaks gives off all three");
        check(outside == 0, "none goes through the walls");
        check(born > 50 && astray == 0, QStringLiteral("it is born at the liquid: %1 of %2 elsewhere").arg(astray).arg(born));
        check(flown > 50 && worst < 2e-3, "spray falls as Galileo says");
        std::sort(run.begin(), run.end());
    }
    check(runs[0] == runs[1], "the same crowd twice, bit by bit");
    // More than there is room for: the last ones stay.
    SimulationMoment tight = scene({0.5F, 0.7F, 0.64F}, 2000.0F);
    tight.rows.back().values[Most] = 5000.0F;
    SimulationState state;
    lab.run([&](int) { return tight; }, 16, &state);
    const std::vector<Particle> crowd = lab.particles(state);
    check(crowd.size() == 5000 && std::count_if(crowd.begin(), crowd.end(), alive) > 4900, "a full system stays full");
    lab.drop(state);
}

// A step of a full box on the CPU, in 64 bit and as the books have it: particles to the
// faces round them with their affine matrices, gravity, a flow without divergence, back
// to the particles, along the flow.
class Reference {
public:
    Reference(int n, double voxel, double dt) : n_(n), voxel_(voxel), dt_(dt), flow_(3 * n * n * n, 0.0), before_(flow_) {}
    struct Drop {
        double x[3], v[3], c[3][3]; // c[i][part]: change along axis i
    };
    void step(std::vector<Drop>* drops) {
        std::vector<double> weight(flow_.size(), 0.0);
        std::fill(flow_.begin(), flow_.end(), 0.0);
        for (const Drop& d : *drops) {
            for (int part = 0; part < 3; ++part) {
                around(d.x, part, [&](const int (&p)[3], double w, const double (&off)[3]) {
                    if (inside(p)) {
                        flow_[face(part, p)] += w * (d.v[part] + d.c[0][part] * off[0] + d.c[1][part] * off[1] + d.c[2][part] * off[2]);
                        weight[face(part, p)] += w;
                    }
                });
            }
        }
        each([&](int part, const int (&p)[3]) { flow_[face(part, p)] = p[part] == 0 || weight[face(part, p)] == 0.0 ? 0.0 : flow_[face(part, p)] / weight[face(part, p)]; });
        before_ = flow_;
        each([&](int part, const int (&p)[3]) { flow_[face(part, p)] += part == 1 && p[1] > 0 ? -static_cast<double>(G) * dt_ : 0.0; });
        project();
        for (Drop& d : *drops) {
            const Drop old = d;
            double now[3] = {};
            double then[3] = {};
            for (int part = 0; part < 3; ++part) {
                for (auto& column : d.c) {
                    column[part] = 0.0;
                }
                around(old.x, part, [&](const int (&p)[3], double w, const double (&off)[3]) {
                    now[part] += w * at(flow_, part, p);
                    then[part] += w * at(before_, part, p);
                    for (int i = 0; i < 3; ++i) { // of the weight along i
                        const double along = 1.0 - std::abs(off[i]);
                        d.c[i][part] += (off[i] > 0.0 ? 1.0 : -1.0) * (along > 1e-12 ? w / along : 0.0) * at(flow_, part, p);
                    }
                });
                d.v[part] = 0.05 * now[part] + 0.95 * (old.v[part] + now[part] - then[part]);
            }
            const double k = dt_ / voxel_;
            double second[3], third[3], place[3];
            for (int i = 0; i < 3; ++i) place[i] = old.x[i] + 0.5 * k * now[i];
            sample(place, second);
            for (int i = 0; i < 3; ++i) place[i] = old.x[i] + 0.75 * k * second[i];
            sample(place, third);
            for (int i = 0; i < 3; ++i) {
                d.x[i] = std::clamp(old.x[i] + k * (2.0 * now[i] + 3.0 * second[i] + 4.0 * third[i]) / 9.0, 0.01, n_ - 0.01);
            }
        }
    }

private:
    bool inside(const int (&p)[3]) const { return std::all_of(p, p + 3, [this](int i) { return i >= 0 && i < n_; }); }
    std::size_t face(int part, const int (&p)[3]) const { return static_cast<std::size_t>(part * n_ * n_ * n_ + p[0] + n_ * (p[1] + n_ * p[2])); }
    double at(const std::vector<double>& field, int part, const int (&p)[3]) const {
        if (p[part] <= 0 || p[part] >= n_) return 0.0; // a wall
        const int q[3] = {std::clamp(p[0], 0, n_ - 1), std::clamp(p[1], 0, n_ - 1), std::clamp(p[2], 0, n_ - 1)};
        return field[face(part, q)];
    }
    template <typename Take>
    void each(Take take) const {
        for (int part = 0; part < 3; ++part) {
            for (int z = 0; z < n_; ++z) for (int y = 0; y < n_; ++y) for (int x = 0; x < n_; ++x) take(part, {x, y, z});
        }
    }
    // The eight faces round a place: weight, way there.
    template <typename Take>
    void around(const double (&x)[3], int part, Take take) const {
        for (int k = 0; k < 8; ++k) {
            int p[3];
            double off[3];
            double w = 1.0;
            for (int i = 0; i < 3; ++i) {
                const double q = x[i] - (i == part ? 0.0 : 0.5);
                p[i] = static_cast<int>(std::floor(q)) + (k >> i & 1);
                off[i] = p[i] - q;
                w *= 1.0 - std::abs(off[i]);
            }
            take(p, w, off);
        }
    }
    void sample(const double (&x)[3], double (&out)[3]) const {
        for (int part = 0; part < 3; ++part) {
            out[part] = 0.0;
            around(x, part, [&](const int (&p)[3], double w, const double (&)[3]) { out[part] += w * at(flow_, part, p); });
        }
    }
    void project() { // Gauss-Seidel until nothing changes
        std::vector<double> pressure(static_cast<std::size_t>(n_ * n_ * n_), 0.0);
        for (int round = 0; round < 4000; ++round) {
            double most = 0.0;
            for (int z = 0; z < n_; ++z) for (int y = 0; y < n_; ++y) for (int x = 0; x < n_; ++x) {
                const int p[3] = {x, y, z};
                double sum = 0.0;
                double count = 0.0;
                for (int i = 0; i < 3; ++i) {
                    int q[3] = {x, y, z};
                    ++q[i];
                    sum -= at(flow_, i, q) - at(flow_, i, p);
                    if (q[i] < n_) { sum += pressure[face(0, q)]; count += 1.0; }
                    q[i] -= 2;
                    if (q[i] >= 0) { sum += pressure[face(0, q)]; count += 1.0; }
                }
                double& own = pressure[face(0, p)];
                const double wanted = own + 1.8 * (sum / count - own);
                most = std::max(most, std::abs(wanted - own));
                own = wanted;
            }
            if (most < 1e-10) break;
        }
        each([&](int part, const int (&p)[3]) {
            if (p[part] > 0) {
                int q[3] = {p[0], p[1], p[2]};
                --q[part];
                flow_[face(part, p)] -= pressure[face(0, p)] - pressure[face(0, q)];
            }
        });
    }

    const int n_;
    const double voxel_, dt_;
    std::vector<double> flow_, before_;
};

void testAgainstReference(Lab& lab) {
    constexpr int N = 16;
    SimulationRow solver = liquidSolver({0.32F, 0.32F, 0.32F}, 0.01F); // 16^3 cells of 2 cm
    solver.values[LiquidSolverValues::Spacing] = 0.0F;
    const SimulationMoment moment = liquidOf({solver});
    LiquidFrame frame;
    frame.grid = liquidGridOf(moment, 1);
    std::vector<Reference::Drop> drops;
    std::uint32_t state32 = 7;
    const auto random = [&state32] {
        state32 = state32 * 747796405U + 2891336453U;
        return static_cast<double>(state32 >> 8U) / 16777216.0;
    };
    for (int i = 0; i < 8 * N * N * N; ++i) {
        Reference::Drop d{};
        const int cell[3] = {i / 8 % N, i / 8 / N % N, i / 8 / N / N};
        for (int k = 0; k < 3; ++k) {
            d.x[k] = cell[k] + 0.5 * (i >> k & 1) + 0.05 + 0.4 * random();
        }
        // Slow whirls, so neighbours go about the same way, and some noise.
        d.v[0] = std::sin(d.x[1] * 0.7) + 0.2 * random();
        d.v[1] = std::cos(d.x[2] * 0.5) + 0.2 * random();
        d.v[2] = std::sin(d.x[0] * 0.6) + 0.2 * random();
        for (auto& column : d.c) {
            for (double& c : column) {
                c = 0.125 * std::floor(random() * 4.0 - 2.0); // exact in 16 bit
            }
        }
        drops.push_back(d);
    }
    frame.particles = static_cast<std::int32_t>(drops.size());
    frame.counts[0] = static_cast<std::uint32_t>(frame.particles);
    frame.words.resize(drops.size() * LiquidParticles::Words);
    for (std::size_t i = 0; i < drops.size(); ++i) {
        for (std::size_t k = 0; k < 3; ++k) {
            const auto x = static_cast<float>(drops[i].x[k]);
            const auto v = static_cast<float>(drops[i].v[k]);
            std::memcpy(&frame.words[k * drops.size() + i], &x, 4);
            std::memcpy(&frame.words[(3 + k) * drops.size() + i], &v, 4);
        }
        qfloat16 halves[10] = {};
        for (std::size_t c = 0; c < 9; ++c) {
            halves[c] = static_cast<float>(drops[i].c[c / 3][c % 3]);
        }
        for (std::size_t w = 0; w < 5; ++w) {
            std::memcpy(&frame.words[(6 + w) * drops.size() + i], halves + w * 2, 4);
        }
    }
    SimulationState state;
    lab.put(frame, &state);
    const int parts = partsOf(moment, state);
    lab.run([&](int) { return moment; }, 2, &state, 1, 1);
    const Lab::Liquid liquid = lab.liquid(state);
    lab.drop(state);
    Reference reference(N, static_cast<double>(frame.grid.voxel), Frame / parts);
    for (int part = 0; part < parts; ++part) {
        reference.step(&drops);
    }
    require(liquid.places.size() == drops.size(), "no particle gets lost");
    double place = 0.0, speed = 0.0, most = 0.0;
    for (std::size_t i = 0; i < drops.size(); ++i) {
        const Vec3 at = (liquid.places[i] - frame.grid.origin) * (1.0F / frame.grid.voxel);
        const float got[2][3] = {{at.x, at.y, at.z}, {liquid.velocities[i].x, liquid.velocities[i].y, liquid.velocities[i].z}};
        for (std::size_t k = 0; k < 3; ++k) {
            place = std::max(place, std::abs(static_cast<double>(got[0][k]) - drops[i].x[k]));
            speed = std::max(speed, std::abs(static_cast<double>(got[1][k]) - drops[i].v[k]));
            most = std::max(most, std::abs(drops[i].v[k]));
        }
    }
    std::printf("CPU and GPU, %zu particles, %d parts: places within %.6f voxels, speeds within %.6f of up to %.2f m/s\n", drops.size(), parts, place, speed, most);
    check(place < 0.002, "the GPU moves the particles as the reference on the CPU does");
    check(speed < 0.004, "and gives them the same speed");
}

void testForces(Lab& lab) {
    SimulationRow still = liquidSolver({1.0F, 1.0F, 1.0F}, 0.02F);
    set(still, LiquidSolverValues::Gravity, {0.0F, 0.0F, 0.0F});
    const SimulationRow ball = liquidSource(LiquidShape::Sphere, {0.0F, 0.5F, 0.0F}, {0.4F, 0.4F, 0.4F});
    const auto of = [&](ForceKind kind, float strength, std::initializer_list<float> direction, float response, int frames) {
        SimulationRow row = force(kind, strength, direction, response);
        row.op = SimulationOp::LiquidForce;
        set(row, ForceValues::Position, {0.0F, 0.5F, 0.0F});
        const SimulationMoment moment = liquidOf({still, ball, row});
        SimulationState state;
        lab.run([&](int) { return moment; }, frames, &state);
        Lab::Liquid liquid = lab.liquid(state);
        lab.drop(state);
        return liquid;
    };
    const Vec3 pushed = middleOf(of(ForceKind::Gravity, 2.0F, {1.0F, 0.0F, 0.0F}, 0.0F, 6).velocities);
    check(std::abs(pushed.x - 0.5F) < 0.03F && std::abs(pushed.y) < 0.01F, QStringLiteral("2 m/s2 for a quarter of a second: %1 m/s").arg(static_cast<double>(pushed.x)));
    const Lab::Liquid whirled = of(ForceKind::Vortex, 1.0F, {0.0F, 1.0F, 0.0F}, 10.0F, 6);
    double turn = 0.0;
    for (std::size_t i = 0; i < whirled.places.size(); ++i) {
        turn += static_cast<double>(cross(whirled.places[i] - Vec3{0.0F, 0.5F, 0.0F}, whirled.velocities[i]).y);
    }
    check(std::abs(turn) / static_cast<double>(whirled.places.size()) > 0.02, "a vortex turns it");
    // Confinement keeps a whirl alive that the grid would wear out.
    double energy[2] = {};
    for (const int confined : {0, 1}) {
        SimulationRow solver = still;
        solver.values[LiquidSolverValues::Flip] = 0.0F;
        solver.values[LiquidSolverValues::Vorticity] = confined ? 6.0F : 0.0F;
        SimulationRow row = force(ForceKind::Turbulence, 2.0F, {0.0F, 1.0F, 0.0F}, 20.0F);
        row.op = SimulationOp::LiquidForce;
        row.values[ForceValues::Frequency] = 4.0F;
        SimulationRow calm = row;
        calm.values[ForceValues::Strength] = calm.values[ForceValues::Response] = 0.0F;
        const SimulationRow full = liquidSource(LiquidShape::Box, {0.0F, 0.5F, 0.0F}, {1.0F, 1.0F, 1.0F});
        const SimulationMoment stirred = liquidOf({solver, full, row});
        const SimulationMoment left = liquidOf({solver, full, calm});
        SimulationState state;
        lab.run([&](int frame) { return frame <= 6 ? stirred : left; }, 30, &state);
        for (const Vec3& v : lab.liquid(state).velocities) {
            energy[confined] += static_cast<double>(dot(v, v));
        }
        lab.drop(state);
    }
    std::printf("vorticity: energy %.1f without, %.1f with confinement\n", energy[0], energy[1]);
    check(energy[0] > 0.0 && energy[1] > 1.2 * energy[0] && energy[1] < 100.0 * energy[0], "confinement keeps whirls alive and does not blow up");
}

// Bit by bit; the order of the particles is that in which the GPU got to them.
bool isSame(const LiquidFrame& a, const LiquidFrame& b) {
    const auto sorted = [](const LiquidFrame& f) {
        std::vector<std::array<std::uint32_t, LiquidParticles::Words>> all(static_cast<std::size_t>(f.particles));
        for (std::size_t i = 0; i < all.size(); ++i) {
            for (std::size_t s = 0; s < all[i].size(); ++s) {
                all[i][s] = f.words[s * all.size() + i];
            }
        }
        std::sort(all.begin(), all.end());
        return all;
    };
    return a.particles == b.particles && a.bricks == b.bricks && a.cells == b.cells && sorted(a) == sorted(b);
}
// Going back and on, with too little room at first, from a file.
void testStates(Lab& lab) {
    SimulationRow solver = liquidSolver({0.8F, 0.8F, 0.4F}, 0.02F);
    solver.values[LiquidSolverValues::Band] = 4.0F;
    const SimulationMoment moment = liquidOf({solver, liquidSource(LiquidShape::Box, {-0.2F, 0.3F, 0.0F}, {0.4F, 0.6F, 0.4F})});
    std::vector<std::uint64_t> steps;
    const std::vector<SimulationFrame> frames = lab.shown(moment, {5, 30, 14, 30}, 1.0F, &steps);
    check(isSame(frames[1].liquid, frames[3].liquid) && frames[1].liquid.particles > 5000, "going back and on again gives the same bits");
    check(steps[2] - steps[1] <= 12 && steps[3] - steps[2] <= 12, QStringLiteral("it goes on from saved steps: %1 and %2 steps").arg(steps[2] - steps[1]).arg(steps[3] - steps[2]));
    std::vector<std::uint64_t> tries;
    const std::vector<SimulationFrame> narrow = lab.shown(moment, {5}, 0.05F, &tries);
    check(tries[0] > 5, QStringLiteral("with too little room it is simulated again: %1 steps for 5").arg(tries[0]));
    check(isSame(narrow[0].liquid, frames[0].liquid), "and is the same then");

    const QByteArray file = SimulationFile::pack(frames[1]);
    auto read = std::make_shared<SimulationFrame>();
    QString error;
    check(SimulationFile::unpack(file, read.get(), &error) && *read == frames[1], "a bake holds the liquid without loss " + error);
    std::printf("file: %d particles, %.2f MB instead of %.2f MB\n", read->liquid.particles, static_cast<double>(file.size()) / 1e6, static_cast<double>(read->bytes()) / 1e6);
    QByteArray broken = file;
    broken[broken.size() - 100] = static_cast<char>(broken[broken.size() - 100] ^ 4);
    SimulationFrame none;
    check(!SimulationFile::unpack(broken, &none, &error), "damage is noticed");
    const std::vector<SimulationFrame> loaded = lab.shown(moment, {30}, 1.0F, nullptr, read);
    check(loaded[0].liquid.words == frames[1].liquid.words && loaded[0].liquid.cells == frames[1].liquid.cells, "and brings it back onto the GPU");
}
void measure(Lab& lab) {
    for (const float separation : {0.0125F, 0.0075F}) {
        for (const float band : {0.0F, 4.0F}) {
            SimulationRow solver = liquidSolver({4.0F, 2.0F, 2.0F}, separation);
            solver.values[LiquidSolverValues::Band] = band;
            const SimulationMoment moment = liquidOf({solver, liquidSource(LiquidShape::Box, {-1.25F, 0.6F, 0.0F}, {1.5F, 1.2F, 2.0F})});
            SimulationState state;
            const double ms = lab.run([&](int) { return moment; }, 12, &state);
            const LiquidState::Report report = state.liquid.report(UINT64_MAX);
            std::printf("time: %dx%dx%d cells, band %.0f, %.2f M particles, %.1f ms a frame of %d parts, %u rounds, %llu MB\n", state.liquid.grid.size[0], state.liquid.grid.size[1],
                        state.liquid.grid.size[2], static_cast<double>(band), report.particles * 1e-6, ms, partsOf(moment, state), report.rounds,
                        static_cast<unsigned long long>(LiquidSolver::bytesOf(state.liquid.grid, state.liquid.room) >> 20));
            lab.drop(state);
        }
    }
}

} // namespace

// Names of tests: only those. "--time": how long it takes.
void testShared(Lab& lab) {
    lab.checkShared("liquid", liquidOf({liquidSolver({1.6F, 1.6F, 1.6F}, 0.0125F), liquidSource(LiquidShape::Box, {-0.3F, 0.4F, 0.0F}, {0.8F, 0.8F, 1.2F})}), 6, 512ULL << 20);
}

int main(int argc, char** argv) {
    QGuiApplication app(argc, argv);
    const std::vector<std::string> wanted(argv + 1, argv + argc);
    Lab lab;
    if (!wanted.empty() && wanted.front() == "--time") {
        measure(lab);
        return 0;
    }
    const std::pair<const char*, void (*)(Lab&)> tests[] = {
        {"FreeFall", testFreeFall},
        {"AgainstReference", testAgainstReference},
        {"Forces", testForces},
        {"States", testStates},
        {"StillWater", testStillWater},
        {"Dam", testDam},
        {"Room", testRoom},
        {"Obstacles", testObstacles},
        {"Viscosity", testViscosity},
        {"Tension", testTension},
        {"Pouring", testPouring},
        {"SameBits", testSameBits},
        {"Whitewater", testWhitewater},
        {"Shared", testShared}};
    for (const auto& [name, test] : tests) {
        if (wanted.empty() || std::find(wanted.begin(), wanted.end(), name) != wanted.end()) {
            test(lab);
        }
    }
    return finish("liquid_solver_tests");
}
