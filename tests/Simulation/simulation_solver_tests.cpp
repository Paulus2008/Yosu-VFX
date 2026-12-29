// The solvers on the GPU against what mechanics says, without any graph or picture:
// flight, drag, bounces and walls, where particles come from, divergence, buoyancy,
// what a volume holds, the same bits twice, the distance field; and how long it takes.

#include "Support/TestCheck.h"

#include "SimulationLab.h"

#include "backend/Simulation/SignedDistance.h"

#include <QElapsedTimer>
#include <QGuiApplication>
#include <qfloat16.h>

#include <cmath>
#include <cstring>
#include <functional>

using namespace fxtest;
using namespace simlab;

namespace {

void testFlight(Lab& lab) {
    const SimulationMoment moment = systemOf({emitter(480.0F, 1000.0F, 5.0F), force(ForceKind::Gravity, 9.81F, {0.0F, -1.0F, 0.0F})});
    SimulationState state;
    lab.run([&](int) { return moment; }, 24, &state);
    const std::vector<Particle> all = lab.particles(state);
    check(all.size() == 480, QStringLiteral("480 a second make %1 in one").arg(all.size()));
    float worst = 0.0F;
    float oldest = 0.0F;
    for (const Particle& p : all) {
        worst = std::max(worst, std::abs(p.y - (5.0F * p.age - 0.5F * 9.81F * p.age * p.age)));
        oldest = std::max(oldest, p.age);
    }
    check(worst < 2e-3F, QStringLiteral("flight off by %1 m").arg(worst));
    check(oldest > 0.99F && oldest <= 1.0001F, QStringLiteral("oldest %1 s").arg(oldest));
    std::printf("  flight: at most %.4f m off after 1 s\n", static_cast<double>(worst));
    lab.drop(state);
}

void testDrag(Lab& lab) {
    const SimulationMoment moment = systemOf({emitter(240.0F, 1000.0F, 10.0F), force(ForceKind::Drag, 2.0F, {0.0F, 1.0F, 0.0F})});
    SimulationState state;
    lab.run([&](int) { return moment; }, 48, &state);
    float worst = 0.0F;
    for (const Particle& p : lab.particles(state)) {
        worst = std::max(worst, std::abs(p.vy - 10.0F * std::exp(-2.0F * p.age)) / 10.0F);
    }
    check(worst < 1e-3F, QStringLiteral("drag off by %1 of the speed").arg(worst));
    lab.drop(state);

    // Wind takes them to its speed, and never beyond, however strong it grips.
    const SimulationMoment storm = systemOf({emitter(240.0F, 1000.0F, 0.0F), force(ForceKind::Wind, 7.0F, {1.0F, 0.0F, 0.0F}, 500.0F)});
    lab.run([&](int) { return storm; }, 24, &state);
    bool steady = true;
    for (const Particle& p : lab.particles(state)) {
        steady = steady && (p.age < 0.05F || std::abs(p.vx - 7.0F) < 1e-3F);
    }
    check(steady, "wind settles at its speed");
    lab.drop(state);
}

// Air by size and density: v = v0 / (1 + k v0 t), k = 3/4 x 0.47 x 1.2 / (density x size).
void testAir(Lab& lab) {
    const auto speedOf = [&](float size, float density) {
        SimulationMoment moment = systemOf({emitter(24.0F, 1000.0F, 40.0F), force(ForceKind::Gravity, 0.0F, {0.0F, -1.0F, 0.0F})});
        SimulationRow& air = moment.rows[1];
        air.values.resize(ForceValues::BodyDensity + 1, 0.0F);
        air.values[ForceValues::Kind] = static_cast<float>(ForceValues::Air);
        air.values[ForceValues::BodySize] = size;
        air.values[ForceValues::BodyDensity] = density;
        SimulationState state;
        lab.run([&](int) { return moment; }, 24, &state, 4);
        const std::vector<Particle> all = lab.particles(state);
        lab.drop(state);
        const Particle& oldest = *std::max_element(all.begin(), all.end(), [](const Particle& a, const Particle& b) { return a.age < b.age; });
        return std::pair<double, double>(oldest.vy, oldest.age);
    };
    for (const auto& [name, size, density] : {std::tuple<const char*, float, float>{"a spark", 0.0008F, 7800.0F}, {"a lump of steel", 0.05F, 7800.0F}}) {
        const auto [speed, age] = speedOf(size, density);
        const double k = 0.75 * 0.47 * 1.2 / (static_cast<double>(density) * size);
        const double wanted = 40.0 / (1.0 + k * 40.0 * age);
        check(std::abs(speed - wanted) < 0.03 * wanted, QStringLiteral("%1 in the air: %2 m/s after %3 s, not %4").arg(QLatin1String(name)).arg(wanted).arg(age).arg(speed));
    }
}

void testCollision(Lab& lab) {
    SimulationRow floor = rowOf(SimulationOp::Collision, 7);
    set(floor, 0, {1.0F, 0.0F, 0.5F, 0.0F, 0.01F, 0.0F, 0.1F});
    SimulationRow above = emitter(500.0F, 4000.0F, 0.0F);
    above.values[EmitterValues::Position + 1] = 1.0F;
    const SimulationRow gravity = force(ForceKind::Gravity, 9.81F, {0.0F, -1.0F, 0.0F});
    SimulationState state;
    SimulationMoment moment = systemOf({above, gravity, floor});
    lab.run([&](int) { return moment; }, 72, &state, 4);
    float lowest = 1.0F;
    float rebound = 0.0F;
    const float fall = std::sqrt(2.0F / 9.81F);
    for (const Particle& p : lab.particles(state)) {
        lowest = std::min(lowest, p.y);
        if (p.age > fall + 0.05F && p.age < fall * 1.9F) rebound = std::max(rebound, p.y);
    }
    check(lowest >= 0.00099F, QStringLiteral("below the floor: %1").arg(lowest));
    check(std::abs(rebound - 0.25F) < 0.05F, QStringLiteral("half the speed is a quarter of the height: %1").arg(rebound));
    lab.drop(state);

    // Fast ones against a sphere: none inside, at one step a frame.
    SimulationRow ball = rowOf(SimulationOp::Collision, 7);
    set(ball, 0, {0.0F, 0.0F, 0.2F, 0.1F, 0.0F, 0.0F, 0.1F});
    ball.geometry = meshRecipe([](std::vector<float>& v) { v[SceneValues::MeshSource] = 3.0F; });
    SimulationRow rain = emitter(20000.0F, 40000.0F, 40.0F);
    set(rain, EmitterValues::Shape, {1.0F, 0.0F, 6.0F, 0.0F, 0.0F, 0.0F, 0.0F, 2.0F, 0.1F, 2.0F});
    set(rain, EmitterValues::Direction, {0.0F, -1.0F, 0.0F});
    moment = systemOf({rain, ball});
    lab.run([&](int) { return moment; }, 24, &state);
    SceneAssetCache assets;
    SimulationStepper stepper(assets, SceneImportOptions());
    const SimulationStep step = stepper.step(SimulationRecipe(), moment, nullptr, 1.0F, nullptr);
    require(step.surfaces.size() == 1, "the sphere is a surface");
    const SignedDistance& distance = step.surfaces[0]->distance;
    int inside = 0;
    int through = 0;
    for (const Particle& p : lab.particles(state)) {
        inside += p.alive() && distance.at({p.x, p.y, p.z}) < -0.02F ? 1 : 0;
        through += p.alive() && p.y < -0.6F && std::hypot(p.x, p.z) < 0.3F && std::abs(p.vx) + std::abs(p.vz) < 1e-6F ? 1 : 0;
    }
    check(inside == 0 && through == 0, QStringLiteral("%1 in the sphere, %2 through it").arg(inside).arg(through));
    lab.drop(state);

    // A card, thinner than any step.
    SimulationRow card = ball;
    card.geometry = meshRecipe([](std::vector<float>& v) { v[SceneValues::RotateX] = -90.0F; }, SceneOp::Card);
    SimulationRow narrow = rain;
    set(narrow, EmitterValues::Size, {0.5F, 0.1F, 0.5F});
    moment = systemOf({narrow, card});
    lab.run([&](int) { return moment; }, 24, &state);
    through = 0;
    for (const Particle& p : lab.particles(state)) {
        through += p.y < -0.01F && std::abs(p.x) < 0.3F && std::abs(p.z) < 0.3F ? 1 : 0;
    }
    check(through == 0, QStringLiteral("%1 through the card").arg(through));
    lab.drop(state);
}

void testShapes(Lab& lab) {
    const auto ball = meshRecipe([](std::vector<float>& v) { v[SceneValues::MeshSource] = 3.0F; });
    SceneAssetCache assets;
    SimulationStepper stepper(assets, SceneImportOptions());
    for (const EmitterShape shape : {EmitterShape::Surface, EmitterShape::Inside}) {
        SimulationRow row = emitter(48000.0F, 10000.0F, 0.0F);
        row.values[EmitterValues::Shape] = static_cast<float>(shape);
        row.geometry = ball;
        const SimulationMoment moment = systemOf({row});
        SimulationState state;
        lab.run([&](int) { return moment; }, 5, &state);
        const std::vector<Particle> all = lab.particles(state);
        const SimulationStep step = stepper.step(SimulationRecipe(), moment, nullptr, 1.0F, nullptr);
        const float cell = step.surfaces[0]->distance.cell;
        Vec3 middle{};
        float off = 0.0F;
        for (const Particle& p : all) {
            const float d = step.surfaces[0]->distance.at({p.x, p.y, p.z});
            off = std::max(off, shape == EmitterShape::Surface ? std::abs(d) : d);
            middle = middle + Vec3{p.x, p.y, p.z} * (1.0F / static_cast<float>(all.size()));
        }
        check(all.size() == 10000 && off < cell, QStringLiteral("shape %1: %2 off the surface").arg(static_cast<int>(shape)).arg(off));
        check(length(middle) < 0.02F, QStringLiteral("shape %1: spread evenly (%2)").arg(static_cast<int>(shape)).arg(length(middle)));
        lab.drop(state);
    }
}

void testRepeats(Lab& lab) {
    SimulationRow row = emitter(20000.0F, 6000.0F, 3.0F); // more than there is room for
    set(row, EmitterValues::Life, {0.4F, 0.5F, 3.0F, 0.5F, 0.0F, 1.0F, 0.0F, 40.0F});
    SimulationRow whirl = force(ForceKind::Turbulence, 4.0F, {0.0F, 1.0F, 0.0F}, 3.0F);
    whirl.values[ForceValues::Evolution] = 1.0F;
    const SimulationMoment moment = systemOf({row, whirl, force(ForceKind::Vortex, 2.0F, {0.0F, 1.0F, 0.0F}, 2.0F)});
    std::vector<Particle> first;
    for (int round = 0; round < 2; ++round) {
        SimulationState state;
        lab.run([&](int) { return moment; }, 30, &state, 2);
        const std::vector<Particle> now = lab.particles(state);
        if (round == 0) {
            first = now;
            bool sane = true;
            for (const Particle& p : now) sane = sane && std::isfinite(p.x + p.y + p.z + p.vx + p.vy + p.vz);
            check(sane && now.size() == 6000, "a full system goes on");
        } else {
            check(std::memcmp(first.data(), now.data(), now.size() * sizeof(Particle)) == 0, "the same bits twice");
        }
        lab.drop(state);
    }
}

float cellOf(const std::vector<float>& field, const SimulationGrid& g, int x, int y, int z, int part) {
    return field[(static_cast<std::size_t>(x) + static_cast<std::size_t>(g.size[0]) * (static_cast<std::size_t>(y) + static_cast<std::size_t>(g.size[1]) * static_cast<std::size_t>(z))) * 4 + static_cast<std::size_t>(part)];
}

void testVolume(Lab& lab) {
    const SimulationMoment moment = volumeOf({solver(0, 2.0F), source(0.3F, 0.4F, 2.0F, 1.0F)});
    SimulationState state;
    lab.run([&](int) { return moment; }, 24, &state);
    const SimulationGrid grid = state.volumes[0].grid;
    check(grid.size[0] == 128 && grid.size[1] == 128 && grid.size[2] == 128, "128 along an edge");
    const std::vector<float> scalars = lab.scalars(state);
    const std::vector<float> flow = lab.velocity(state);
    const std::vector<bool> enclosed = lab.enclosed(state);
    double mass = 0.0;
    double height = 0.0;
    double side = 0.0;
    double residual = 0.0;
    double change = 0.0;
    float fastest = 0.0F;
    bool sane = true;
    for (int z = 1; z < grid.size[2] - 1; ++z) {
        for (int y = 1; y < grid.size[1] - 1; ++y) {
            for (int x = 1; x < grid.size[0] - 1; ++x) {
                const double density = cellOf(scalars, grid, x, y, z, 0);
                sane = sane && std::isfinite(density) && density >= 0.0;
                mass += density;
                height += density * (y + 0.5) * grid.voxel;
                side += density * (x + 0.5 - grid.size[0] * 0.5) * grid.voxel;
                fastest = std::max(fastest, cellOf(flow, grid, x, y, z, 1));
                if (!enclosed[static_cast<std::size_t>(x) + static_cast<std::size_t>(grid.size[0]) * (static_cast<std::size_t>(y) + static_cast<std::size_t>(grid.size[1]) * static_cast<std::size_t>(z))]) {
                    continue;
                }
                const float parts[3] = {cellOf(flow, grid, x + 1, y, z, 0) - cellOf(flow, grid, x, y, z, 0),
                                        cellOf(flow, grid, x, y + 1, z, 1) - cellOf(flow, grid, x, y, z, 1),
                                        cellOf(flow, grid, x, y, z + 1, 2) - cellOf(flow, grid, x, y, z, 2)};
                const double d = static_cast<double>(parts[0]) + parts[1] + parts[2];
                residual += d * d;
                change += parts[0] * parts[0] + parts[1] * parts[1] + parts[2] * parts[2];
            }
        }
    }
    const double voxel = std::pow(grid.voxel, 3.0);
    const double fed = 2.0 * (4.0 / 3.0) * 3.14159265 * std::pow(0.2, 3.0); // density a second x the ball x 1 s
    const double relative = std::sqrt(residual / std::max(change, 1e-20));
    std::printf("  volume: mass %.4f of %.4f, middle at %.3f m, fastest %.2f m/s, divergence %.4f of the gradient\n", mass * voxel, fed, height / mass,
                static_cast<double>(fastest), relative);
    check(sane, "densities are numbers and not negative");
    check(std::abs(mass * voxel / fed - 1.0) < 0.15, "what was fed is there");
    check(height / mass > 0.45 && fastest > 0.3F, "what is hot rises");
    check(std::abs(side / mass) < 0.02, "and stays in the middle");
    check(relative < 0.05, "nothing flows out of a cell");
    lab.drop(state);

    // Walls: nothing gets into them.
    SimulationMoment blocked = volumeOf({solver(0, 2.0F), source(0.3F, 0.4F, 2.0F, 1.0F)});
    SimulationRow box = rowOf(SimulationOp::VolumeCollision, VolumeCollisionValues::Count);
    box.values[VolumeCollisionValues::Push] = 1.0F;
    box.geometry = meshRecipe([](std::vector<float>& v) {
        v[SceneValues::TranslateY] = 1.0F;
        v[SceneValues::UniformScale] = 0.5F;
    });
    blocked.volumes[0].obstacles.push_back(static_cast<std::int32_t>(blocked.rows.size()));
    blocked.rows.push_back(box);
    lab.run([&](int) { return blocked; }, 24, &state);
    const std::vector<float> around = lab.scalars(state);
    const std::vector<float> walls = lab.velocity(state);
    double within = 0.0;
    double total = 0.0;
    int solid = 0;
    for (int z = 0; z < 128; ++z) {
        for (int y = 0; y < 128; ++y) {
            for (int x = 0; x < 128; ++x) {
                const float density = cellOf(around, state.volumes[0].grid, x, y, z, 0);
                total += density;
                const int margin = 3;
                bool deep = true;
                for (int s = -margin; s <= margin; s += margin * 2) {
                    deep = deep && x + s >= 0 && x + s < 128 && y + s >= 0 && y + s < 128 && z + s >= 0 && z + s < 128 &&
                           cellOf(walls, state.volumes[0].grid, x + s, y, z, 3) > 0.5F && cellOf(walls, state.volumes[0].grid, x, y + s, z, 3) > 0.5F &&
                           cellOf(walls, state.volumes[0].grid, x, y, z + s, 3) > 0.5F;
                }
                solid += deep ? 1 : 0;
                within += deep ? density : 0.0F;
            }
        }
    }
    check(solid > 5000 && within < 0.002 * total, QStringLiteral("a box is in the way (%1 cells, %2 of %3 in it)").arg(solid).arg(within).arg(total));
    lab.drop(state);
}

// Smoke that fills its box and more thins out before the open sides, so that nobody sees the box.
void testSides(Lab& lab) {
    for (const bool floor : {false, true}) {
        SimulationMoment moment = volumeOf({solver(0, 2.0F), source(1.0F, 8.0F, 2.0F, 0.0F)});
        moment.rows[0].values[SolverValues::Buoyancy] = 0.0F;
        moment.rows[0].values[SolverValues::Floor] = floor ? 1.0F : 0.0F;
        SimulationState state;
        lab.run([&](int) { return moment; }, 12, &state);
        const SimulationGrid grid = state.volumes[0].grid;
        const std::vector<float> smoke = lab.scalars(state);
        const int last = grid.size[0] - 1;
        const int half = grid.size[0] / 2;
        const float middle = cellOf(smoke, grid, half, half, half, 0);
        const float sides[] = {cellOf(smoke, grid, 0, half, half, 0), cellOf(smoke, grid, last, half, half, 0), cellOf(smoke, grid, half, last, half, 0),
                               cellOf(smoke, grid, half, half, 0, 0), cellOf(smoke, grid, half, half, last, 0)};
        check(middle > 0.5F && *std::max_element(std::begin(sides), std::end(sides)) < 0.01F * middle, QStringLiteral("smoke of %1 is gone at the sides").arg(middle));
        const float ground = cellOf(smoke, grid, half, 0, half, 0);
        check(floor ? ground > 0.8F * middle : ground < 0.01F * middle, QStringLiteral("on a floor it stays: %1 of %2").arg(ground).arg(middle));
        float jump = 0.0F;
        for (int x = 0; x < half; ++x) {
            jump = std::max(jump, std::abs(cellOf(smoke, grid, x + 1, half, half, 0) - cellOf(smoke, grid, x, half, half, 0)));
        }
        check(jump < 0.45F * middle, QStringLiteral("without a step: %1 of %2").arg(jump).arg(middle));
        lab.drop(state);
    }
}

void testDistance() {
    // A box of twelve triangles: the exact distance is known.
    const Vec3 h{0.5F, 0.3F, 0.8F};
    std::vector<SimulationTriangle> box;
    for (int axis = 0; axis < 3; ++axis) {
        for (const float s : {-1.0F, 1.0F}) {
            const auto corner = [&](float u, float v) {
                float p[3];
                p[axis] = s;
                p[(axis + 1) % 3] = u;
                p[(axis + 2) % 3] = v;
                return Vec3{p[0] * h.x, p[1] * h.y, p[2] * h.z};
            };
            box.push_back({corner(-1, -1), corner(1, -1), corner(1, 1)});
            box.push_back({corner(-1, -1), corner(1, 1), corner(-1, 1)});
        }
    }
    const SignedDistance field = SignedDistance::of(box, 48);
    float worst = 0.0F;
    for (int z = 0; z < field.size[2]; ++z) {
        for (int y = 0; y < field.size[1]; ++y) {
            for (int x = 0; x < field.size[0]; ++x) {
                const Vec3 p = field.origin + Vec3{static_cast<float>(x), static_cast<float>(y), static_cast<float>(z)} * field.cell;
                const Vec3 q{std::abs(p.x) - h.x, std::abs(p.y) - h.y, std::abs(p.z) - h.z};
                const float exact = length(Vec3{std::max(q.x, 0.0F), std::max(q.y, 0.0F), std::max(q.z, 0.0F)}) + std::min(std::max({q.x, q.y, q.z}), 0.0F);
                worst = std::max(worst, std::abs(field.at(p) - exact));
            }
        }
    }
    check(worst < 1e-3F, QStringLiteral("distance to a box off by %1").arg(worst));
    box.pop_back(); // open: no inside anywhere where two rays see the hole
    check(SignedDistance::of({}, 48).isEmpty() && SignedDistance::of({box.front()}, 48).at({0.0F, 0.0F, 0.0F}) > 0.0F, "a triangle alone has no inside");
}

void testTimes(Lab& lab) {
    SimulationRow row = emitter(4.0e7F, 2.0e6F, 3.0F);
    set(row, EmitterValues::Shape, {2.0F});
    set(row, EmitterValues::Size, {1.0F, 1.0F, 1.0F});
    SimulationRow whirl = force(ForceKind::Turbulence, 2.0F, {0.0F, 1.0F, 0.0F}, 2.0F);
    SimulationRow floor = rowOf(SimulationOp::Collision, 7);
    set(floor, 0, {1.0F, 0.0F, 0.5F, 0.0F, 0.0F, -2.0F, 0.1F});
    const SimulationMoment moment = systemOf({row, whirl, force(ForceKind::Gravity, 9.81F, {0.0F, -1.0F, 0.0F}), floor});
    SimulationState state;
    // Full after two frames: from then on only a few are born.
    std::printf("  2 000 000 particles, turbulence + gravity + floor: %.2f ms a frame\n", lab.run([&](int i) {
                    SimulationMoment m = moment;
                    m.rows[0].values[EmitterValues::Rate] = i < 2 ? 4.0e7F : 1000.0F;
                    return m;
                }, 8, &state));
    lab.drop(state);
    for (int resolution = 0; resolution < static_cast<int>(std::size(SimulationResolutions)); ++resolution) {
        SimulationRow grid = solver(resolution, 2.0F);
        grid.values[SolverValues::Vorticity] = 0.3F;
        const SimulationMoment volume = volumeOf({grid, source(0.3F, 0.4F, 2.0F, 1.0F)});
        const double ms = lab.run([&](int) { return volume; }, 4, &state);
        std::printf("  volume %d^3, 60 pressure iterations: %.1f ms a frame, %.0f MB kept\n", SimulationResolutions[resolution], ms,
                    static_cast<double>(state.bytes()) / 1048576.0);
        check(state.volumes[0].grid.size[0] == SimulationResolutions[resolution], "the resolution asked for");
        lab.drop(state);
    }
}

} // namespace

int main(int argc, char** argv) {
    QGuiApplication app(argc, argv);
    testDistance();
    {
        Lab lab;
        testFlight(lab);
        testDrag(lab);
        testAir(lab);
        testCollision(lab);
        testShapes(lab);
        testRepeats(lab);
        testVolume(lab);
        testSides(lab);
        lab.room(systemOf({emitter(480.0F, 5000.0F, 5.0F), force(ForceKind::Gravity, 9.81F, {0.0F, -1.0F, 0.0F})}));
        testTimes(lab);
    }
    return finish("simulation_solver_tests");
}
