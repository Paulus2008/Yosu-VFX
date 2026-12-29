// Cloth, ropes and soft bodies from the nodes on: against formulas of statics, what holds,
// blows and tears them, what they and rigid bodies do to each other, and that the same steps
// give the same bits.

#if defined(FX_WITH_ALEMBIC)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <Alembic/AbcCoreOgawa/All.h>
#include <Alembic/AbcGeom/All.h>
#endif

#include "xpbd_granular_ocean_parts.h"

#include "SimulationStudio.h"
#include "Support/GraphBuild.h"

#include "backend/Scene3D/Graph/SceneParameters.h"
#include "backend/Simulation/Rigid/RigidFlow.h"
#include "backend/Simulation/SurfaceSequence.h"

#include <QElapsedTimer>

#include <cmath>
#include <filesystem>
#include <fstream>

using namespace fxtest;
using namespace simstudio;

namespace {

namespace D = DeformableValues;
namespace P = DeformablePinValues;
namespace X = DeformerSolverValues;

using Values = std::initializer_list<std::pair<int, float>>;
constexpr float Frame = 1.0F / 25.0F;

struct Set { // what bends, and all round it
    EffectStack stack;
    int subnet = 0;
    int output = 0;
    int input = 0;
    int solver = 0;
    int last = 0;   // of the chain that ends in the solver
    int bodies = 0; // the solver of the rigid ones

    explicit Set(Values values = {}) {
        subnet = addNode(stack, "simulation.subnet");
        output = inside(stack, subnet, "simulation.output");
        input = inside(stack, subnet, "simulation.input");
        stack.remove(stack.indexOfNode(inside(stack, subnet, "simulation.particleEmitter")));
        solver = addNode(stack, "simulation.deformerSolver", subnet);
        require(stack.connect(solver, output, EffectPorts::Deformables), "it is shown");
        change(solver, {{X::Ground, 0.0F}});
        change(solver, values);
    }
    void change(int node, Values values) {
        for (const auto& [index, value] : values) {
            set(stack, node, index, value);
        }
    }
    void chain(int node) {
        require((last == 0 || stack.connect(last, node)) && stack.connect(node, solver), "one more");
        last = node;
    }
    void key(int node, int value, std::initializer_list<std::pair<int, float>> keys) {
        const int index = stack.indexOfNode(node);
        EffectAnimation animation = stack.instances()[static_cast<std::size_t>(index)].animation;
        for (const auto& [frame, to] : keys) {
            animation.setKey(value, frame, to);
        }
        require(stack.setNodeData(index, stack.instances()[static_cast<std::size_t>(index)].values, animation, nullptr), "a key");
    }
    int mesh(float source, Vec3 at, Vec3 size, float turnX = 0.0F) {
        const int node = addNode(stack, "scene3d.mesh", subnet);
        change(node, {{SceneValues::MeshSource, source}, {0, at.x}, {1, at.y}, {2, at.z}, {SceneValues::RotateX, turnX}, {SceneValues::ScaleX, size.x},
                      {SceneValues::ScaleX + 1, size.y}, {SceneValues::ScaleX + 2, size.z}});
        return node;
    }
    int object(DeformableKind kind, int geometry, Values values) {
        const int node = addNode(stack, "simulation.deformable", subnet);
        change(node, {{D::Kind, static_cast<float>(kind)}});
        change(node, values);
        require(geometry == 0 || stack.connect(geometry, node, EffectPorts::Second), "a shape");
        chain(node);
        return node;
    }
    // A sheet that lies or, turned by 90 degrees, hangs.
    int sheet(Vec3 at, float x, float y, Values values, float turnX = 0.0F) { return object(DeformableKind::Cloth, mesh(2.0F, at, {x, 1.0F, y}, turnX), values); }
    int rope(Vec3 from, Vec3 to, Values values) {
        const int node = object(DeformableKind::Rope, 0, {{D::From, from.x}, {D::From + 1, from.y}, {D::From + 2, from.z}, {D::To, to.x}, {D::To + 1, to.y}, {D::To + 2, to.z}});
        change(node, values);
        return node;
    }
    int cube(Vec3 at, float edge, Values values) { return object(DeformableKind::Solid, mesh(1.0F, at, {edge, edge, edge}), values); }
    // It holds what was made before.
    int pin(DeformablePinPlace place, Vec3 at, Vec3 size, Values values = {}) {
        const int node = addNode(stack, "simulation.deformablePin", subnet);
        change(node, {{P::Place, static_cast<float>(place)}, {P::Position, at.x}, {P::Position + 1, at.y}, {P::Position + 2, at.z}, {P::Size, size.x}, {P::Size + 1, size.y}, {P::Size + 2, size.z}});
        change(node, values);
        chain(node);
        return node;
    }
    int body(bool ball, Vec3 at, float edge, float density, Vec3 shape = {1.0F, 1.0F, 1.0F}) {
        const int object = addNode(stack, "simulation.rigidObject", subnet);
        change(object, {{RigidObjectValues::Density, density}, {RigidObjectValues::LinearDamping, 0.0F}, {RigidObjectValues::AngularDamping, 0.0F}});
        if (bodies == 0) {
            bodies = addNode(stack, "simulation.rigidSolver", subnet);
            change(bodies, {{RigidSolverValues::Ground, 0.0F}});
            require(stack.connect(bodies, output, EffectPorts::Mask) && stack.connect(bodies, solver, EffectPorts::Second), "bodies");
        }
        require(stack.connect(mesh(ball ? 3.0F : 1.0F, at, shape * edge), object, EffectPorts::Second) && stack.connect(object, bodies), "a body");
        return object;
    }
};

struct Bent {
    std::vector<float> floats;
    RigidFrameHandle bodies;
    double milliseconds = 0.0;

    // Of a graph with cloth and soft bodies alone, or one rope alone.
    std::size_t points(bool rope = false) const { return rope ? (floats.size() / 8 + 1) / 2 : floats.size() / 8; }
    Vec3 place(std::size_t i) const { return {floats[i * 4], floats[i * 4 + 1], floats[i * 4 + 2]}; }
    Vec3 speed(std::size_t i, bool rope = false) const { return {floats[(points(rope) + i) * 4], floats[(points(rope) + i) * 4 + 1], floats[(points(rope) + i) * 4 + 2]}; }
    float pull(std::size_t rod) const { return floats[(2 * points(true) + points(true) - 1 + rod) * 4 + 3]; }
    float fastest(bool rope = false) const {
        float most = 0.0F;
        for (std::size_t i = 0; i < points(rope); ++i) most = std::max(most, length(speed(i, rope)));
        return most;
    }
    Vec3 mean(bool rope = false) const {
        double sum[3] = {0.0, 0.0, 0.0};
        for (std::size_t i = 0; i < points(rope) * 4; ++i) {
            if (i % 4 < 3) sum[i % 4] += static_cast<double>(floats[i]) / static_cast<double>(points(rope));
        }
        return {static_cast<float>(sum[0]), static_cast<float>(sum[1]), static_cast<float>(sum[2])};
    }
    std::pair<Vec3, Vec3> bounds() const {
        Vec3 low = place(0);
        Vec3 high = low;
        for (std::size_t i = 0; i < points(); ++i) {
            const Vec3 p = place(i);
            low = {std::min(low.x, p.x), std::min(low.y, p.y), std::min(low.z, p.z)};
            high = {std::max(high.x, p.x), std::max(high.y, p.y), std::max(high.z, p.z)};
        }
        return {low, high};
    }
    bool isFinite() const { return !floats.empty() && std::all_of(floats.begin(), floats.end(), [](float v) { return std::isfinite(v); }); }
};
Bent after(Studio& studio, const Set& set, int step) {
    std::size_t node = 0;
    const auto recipe = set.stack.simulationOf(set.subnet, contextAt(step), &node);
    require(recipe != nullptr, "there is a simulation");
    Bent out;
    SimulationFrame frame;
    QString error;
    QElapsedTimer clock;
    clock.start();
    require(studio.frames->simulate(*recipe, node, {}, &frame, &out.bodies, &error), error);
    out.milliseconds = static_cast<double>(clock.nsecsElapsed()) * 1e-6;
    out.floats = std::move(frame.deformer);
    require(out.isFinite(), "all numbers are numbers");
    return out;
}
SimulationMeshesHandle meshesAt(Studio& studio, const Set& set, int step) {
    SimulationMeshesHandle out;
    studio.frames->simulations().meshes(*simulationAt(set.stack, set.subnet, contextAt(step)), {}, true, &out);
    require(out != nullptr, "there are meshes");
    return out;
}
double volumeOf(const MeshData& mesh) {
    double six = 0.0;
    for (std::size_t i = 0; i + 2 < mesh.indices.size(); i += 3) {
        const auto at = [&](std::size_t k) {
            const float* p = mesh.positions.data() + static_cast<std::size_t>(mesh.indices[i + k]) * 3;
            return Vec3{p[0], p[1], p[2]};
        };
        six += static_cast<double>(dot(at(0), cross(at(1), at(2))));
    }
    return six / 6.0;
}

// --- against formulas ----------------------------------------------------------------------

void testStatics(Studio& studio) {
    {
        Set falling;
        falling.sheet({0.0F, 5.0F, 0.0F}, 0.5F, 0.5F, {{D::Drag, 0.0F}, {D::Damping, 0.0F}});
        const Bent start = after(studio, falling, 0);
        const Bent later = after(studio, falling, 10);
        const auto [low, high] = start.bounds();
        const float h = Frame / 20.0F;
        const float wanted = 9.81F * h * h * 200.0F * 201.0F * 0.5F; // of the steps, not of time
        std::printf("  a sheet of %zu points falls %.4f m (worked out %.4f)\n", start.points(), static_cast<double>(start.mean().y - later.mean().y), static_cast<double>(wanted));
        check(std::abs(high.x - low.x - 0.5F) < 1e-4F && std::abs(high.z - low.z - 0.5F) < 1e-4F && start.points() > 150, "it is as large as its geometry");
        check(std::abs(start.mean().y - later.mean().y - wanted) < 1e-3F, "nothing holds it up");
    }
    for (const float stiff : {50.0F, 200.0F}) { // it hangs and gets longer by w g L^2 / 2 k
        Set hanging({{X::Substeps, 40.0F}});
        hanging.sheet({0.0F, 1.0F, 0.0F}, 0.25F, 1.0F, {{D::Stretch, stiff}, {D::Bend, 0.0F}, {D::Drag, 0.0F}, {D::Damping, 4.0F}, {D::Sheet, 0.4F}}, 90.0F);
        hanging.pin(DeformablePinPlace::Box, {0.0F, 1.5F, 0.0F}, {1.0F, 0.01F, 1.0F});
        const Bent still = after(studio, hanging, 80);
        const float longer = 0.5F - still.bounds().first.y;
        const float wanted = 0.4F * 9.81F * 0.5F / stiff;
        std::printf("  cloth of %3.0f N/m gets %.2f mm longer by its weight (worked out %.2f), %.4f m/s left\n", static_cast<double>(stiff), static_cast<double>(longer) * 1000.0, static_cast<double>(wanted) * 1000.0,
                    static_cast<double>(still.fastest()));
        check(longer > 0.6F * wanted && longer < 1.5F * wanted, "about as much as worked out");
    }
    { // a strip bends by w g L^4 / 8 B
        const float bend = 0.057F;
        const float sheet = 0.3F;
        const float free = 0.26F; // from the middle of what is held last
        Set bending({{X::Substeps, 60.0F}});
        bending.sheet({0.0F, 1.0F, 0.0F}, 0.32F, 0.1F, {{D::Detail, 0.04F}, {D::Bend, bend}, {D::Stretch, 20000.0F}, {D::Drag, 0.0F}, {D::Damping, 4.0F}, {D::Sheet, sheet}});
        bending.pin(DeformablePinPlace::Box, {-0.12F, 1.0F, 0.0F}, {0.0805F, 0.1F, 1.0F});
        const Bent still = after(studio, bending, 80);
        const float deep = 1.0F - still.bounds().first.y;
        const float wanted = sheet * 9.81F * std::pow(free, 4.0F) / (8.0F * bend);
        std::printf("  a strip bends %.1f mm (worked out %.1f)\n", static_cast<double>(deep) * 1000.0, static_cast<double>(wanted) * 1000.0);
        check(deep > 0.5F * wanted && deep < 1.7F * wanted, "about as much as worked out");
    }
    { // a rope between two points: a catenary; the pull at its ends is that of half its weight
        Set hanging({{X::Substeps, 40.0F}});
        hanging.rope({-0.5F, 2.0F, 0.0F}, {0.5F, 2.0F, 0.0F}, {{D::Length, 1.25F}, {D::Detail, 0.025F}, {D::RopeBend, 0.0F}, {D::RopeTwist, 0.0F}, {D::Drag, 0.0F}, {D::Damping, 4.0F}, {D::Line, 0.4F}, {D::Radius, 0.002F}});
        hanging.pin(DeformablePinPlace::Start, {}, {0.1F, 0.1F, 0.1F});
        hanging.pin(DeformablePinPlace::End, {}, {0.1F, 0.1F, 0.1F});
        const Bent still = after(studio, hanging, 100);
        float a = 0.1F; // 2 a sinh(1 / 2 a) = 1.25
        for (int i = 0; i < 200; ++i) a += (2.0F * a * std::sinh(0.5F / a) > 1.25F ? 1.0F : -1.0F) * 0.02F * std::pow(0.96F, static_cast<float>(i));
        const float deep = a * (std::cosh(0.5F / a) - 1.0F);
        const float pull = 0.4F * 9.81F * a * std::cosh(0.5F / a);
        const std::size_t middle = still.points(true) / 2;
        std::printf("  a rope hangs %.3f m deep (catenary %.3f) and pulls with %.3f N (%.3f)\n", static_cast<double>(2.0F - still.place(middle).y), static_cast<double>(deep), static_cast<double>(still.pull(0)),
                    static_cast<double>(pull));
        check(std::abs(2.0F - still.place(middle).y - deep) < 0.01F && std::abs(still.pull(0) - pull) < 0.05F * pull, "it hangs as a rope hangs");
    }
    { // a clamped wire bends by w g L^4 / 8 E I
        Set bending({{X::Substeps, 60.0F}});
        bending.rope({0.0F, 1.0F, 0.0F}, {0.28F, 1.0F, 0.0F}, {{D::Detail, 0.04F}, {D::RopeBend, 0.01F}, {D::RopeTwist, 0.01F}, {D::Drag, 0.0F}, {D::Damping, 4.0F}, {D::Line, 0.1F}, {D::Radius, 0.003F}});
        bending.pin(DeformablePinPlace::Start, {}, {0.1F, 0.1F, 0.1F}, {{P::Clamp, 1.0F}});
        const Bent still = after(studio, bending, 100);
        const float deep = 1.0F - still.place(still.points(true) - 1).y;
        const float wanted = 0.1F * 9.81F * std::pow(0.26F, 4.0F) / (8.0F * 0.01F); // from the middle of the rod that is held
        std::printf("  a wire bends %.1f mm (worked out %.1f)\n", static_cast<double>(deep) * 1000.0, static_cast<double>(wanted) * 1000.0);
        check(std::abs(deep - wanted) < 0.2F * wanted, "as much as worked out");
    }
    { // one end is turned by 90 degrees: each rod by its share
        Set twisted({{X::Gravity + 1, 0.0F}, {X::Substeps, 40.0F}});
        twisted.rope({0.0F, 1.0F, 0.0F}, {1.0F, 1.0F, 0.0F}, {{D::Detail, 0.05F}, {D::RopeBend, 1.0F}, {D::RopeTwist, 0.5F}, {D::Drag, 0.0F}, {D::Damping, 6.0F}});
        twisted.pin(DeformablePinPlace::Start, {}, {0.1F, 0.1F, 0.1F}, {{P::Clamp, 1.0F}});
        const int end = twisted.pin(DeformablePinPlace::End, {1.0F, 1.0F, 0.0F}, {0.1F, 0.1F, 0.1F}, {{P::Clamp, 1.0F}});
        twisted.key(end, P::Turn, {{0, 0.0F}, {20, 90.0F}});
        const Bent still = after(studio, twisted, 80);
        const std::size_t rods = still.points(true) - 1;
        const float* first = still.floats.data() + 2 * still.points(true) * 4;
        const auto turnOf = [&](std::size_t rod) { // against the first
            const float* q = first + rod * 4;
            float w = 0.0F;
            for (int k = 0; k < 4; ++k) w += q[k] * first[k];
            return 2.0F * std::acos(std::min(std::abs(w), 1.0F)) * 57.2958F;
        };
        std::printf("  twisted by 90 degrees: %.1f in the middle, %.1f at the end\n", static_cast<double>(turnOf(rods / 2)), static_cast<double>(turnOf(rods - 1)));
        check(std::abs(turnOf(rods - 1) - 90.0F) < 1.0F && std::abs(turnOf(rods / 2) - 47.0F) < 5.0F, "the torsion spreads along it");
    }
    { // a cube under its own weight gets lower by rho g h^2 / 2 E, and no smaller
        const auto standing = [](float poisson) {
            Set cube({{X::Substeps, 40.0F}, {X::Ground, 1.0F}, {X::Friction, 0.0F}});
            cube.cube({0.0F, 0.2F, 0.0F}, 0.4F, {{D::Detail, 0.05F}, {D::Young, 20000.0F}, {D::Poisson, poisson}, {D::Drag, 0.0F}, {D::Damping, 3.0F}, {D::Thickness, 0.0002F}});
            return cube;
        };
        for (const float poisson : {0.0F, 0.3F, 0.48F}) {
            const Set cube = standing(poisson);
            const SimulationMeshesHandle start = meshesAt(studio, cube, 0);
            const SimulationMeshesHandle still = meshesAt(studio, cube, 80);
            const MeshData& before = *start->deformables[0].mesh;
            const MeshData& now = *still->deformables[0].mesh;
            const float lower = (before.boundsMax.y - before.boundsMin.y) - (now.boundsMax.y - now.boundsMin.y);
            const double volume = volumeOf(now) / volumeOf(before);
            std::printf("  a soft cube, Poisson %.2f: %.1f mm lower (worked out %.1f), %.2f %% of its volume\n", static_cast<double>(poisson), static_cast<double>(lower) * 1000.0,
                        1000.0 * 9.81 * 0.16 / 40000.0 * 1000.0, volume * 100.0);
            check(std::abs(volumeOf(before) / 0.064 - 1.0) < 0.01, "what is seen is the geometry");
            check(lower > 0.6F * 0.03924F && lower < 1.5F * 0.03924F, "about as much as worked out");
            check(poisson < 0.4F || std::abs(volume - 1.0) < 0.015, "near 0.5 it keeps its volume");
        }
    }
}

// --- the ground, the wind ------------------------------------------------------------------

void testOutside(Studio& studio) {
    for (const float friction : {0.2F, 0.9F}) { // on a slope of 30 degrees
        const float down = 9.81F * 0.866F;
        const float along = 9.81F * 0.5F;
        Set sliding({{X::Ground, 1.0F}, {X::Friction, 1.0F}, {X::Gravity, along}, {X::Gravity + 1, -down}});
        sliding.sheet({0.0F, 0.0101F, 0.0F}, 0.4F, 0.4F, {{D::Friction, friction}, {D::Drag, 0.0F}, {D::Damping, 0.0F}});
        const float way = after(studio, sliding, 15).mean().x;
        const float wanted = std::max(along - friction * down, 0.0F) * 0.5F * 0.36F;
        std::printf("  cloth with friction %.1f slides %.3f m down 30 degrees (worked out %.3f)\n", static_cast<double>(friction), static_cast<double>(way), static_cast<double>(wanted));
        check(std::abs(way - wanted) < 0.02F + 0.05F * wanted, "Coulomb's friction");
    }
    { // v' = c (u - v)^2 of a sheet across the wind
        Set blown({{X::Gravity + 1, 0.0F}, {X::Wind + 2, 10.0F}, {X::Gusts, 0.0F}});
        blown.sheet({}, 0.5F, 0.5F, {{D::Damping, 0.0F}, {D::Sheet, 0.5F}}, 90.0F);
        const Bent there = after(studio, blown, 10);
        const float c = 0.6F * 1.2F / 0.5F;
        const float wanted = 10.0F - 10.0F / (1.0F + c * 10.0F * 0.4F);
        std::printf("  wind of 10 m/s: %.2f m/s after 0.4 s (worked out %.2f)\n", static_cast<double>(there.speed(there.points() / 2).z), static_cast<double>(wanted));
        check(std::abs(there.speed(there.points() / 2).z - wanted) < 0.1F * wanted, "as fast as worked out");
    }
    { // the same from a volume, at the place where it blows
        Set blown({{X::Gravity + 1, 0.0F}, {X::Gusts, 0.0F}});
        blown.sheet({0.0F, 0.0F, 0.0F}, 0.4F, 0.4F, {{D::Damping, 0.0F}, {D::Sheet, 0.5F}}, 90.0F);
        const int source = addNode(blown.stack, "simulation.volumeSource", blown.subnet);
        const int air = addNode(blown.stack, "simulation.volumeSolver", blown.subnet);
        blown.change(source, {{SourceValues::Shape, 0.0F}, {SourceValues::Noise, 0.0F}, {SourceValues::Velocity + 2, 8.0F}});
        for (int axis = 0; axis < 3; ++axis) {
            blown.change(source, {{SourceValues::Position + axis, 0.0F}, {SourceValues::Size + axis, 2.4F}});
            blown.change(air, {{SolverValues::Centre + axis, 0.0F}, {SolverValues::Size + axis, 4.0F}});
        }
        blown.change(air, {{SolverValues::Resolution, 0.0F}, {SolverValues::Buoyancy, 0.0F}, {SolverValues::Weight, 0.0F}, {SolverValues::Vorticity, 0.0F}, {SolverValues::Turbulence, 0.0F}, {SolverValues::Floor, 0.0F}});
        require(blown.stack.connect(source, air) && blown.stack.connect(air, blown.solver, EffectPorts::Mask), "a volume blows");
        const Bent there = after(studio, blown, 8);
        std::printf("  wind of 8 m/s in a volume: %.2f m/s after 0.32 s\n", static_cast<double>(there.speed(there.points() / 2).z));
        check(there.speed(there.points() / 2).z > 3.5F && there.speed(there.points() / 2).z < 8.0F, "a volume takes it along");
        blown.change(blown.solver, {{X::Flow, 0.0F}});
        check(after(studio, blown, 8).fastest() < 1e-4F, "without Wind of the Volume it does not");
    }
}

// --- pins, tearing -------------------------------------------------------------------------

void testPins(Studio& studio) {
    Set flag;
    const int cloth = flag.sheet({0.0F, 1.0F, 0.0F}, 0.6F, 0.4F, {}, 90.0F);
    const int pin = flag.pin(DeformablePinPlace::Box, {-0.3F, 1.0F, 0.0F}, {0.02F, 1.0F, 0.1F});
    flag.key(pin, P::Move, {{0, 0.0F}, {10, 0.5F}});
    flag.key(pin, P::Holds, {{0, 1.0F}, {29, 1.0F}, {30, 0.0F}});
    const auto held = [](const Bent& bent, const Bent& start) {
        float left = 1e9F;
        for (std::size_t i = 0; i < bent.points(); ++i) {
            if (start.place(i).x < -0.299F) left = std::min(left, bent.place(i).y);
        }
        return left;
    };
    const Bent start = after(studio, flag, 0);
    const Bent moved = after(studio, flag, 28);
    float off = 0.0F;
    for (std::size_t i = 0; i < start.points(); ++i) {
        if (start.place(i).x < -0.299F) off = std::max(off, length(moved.place(i) - start.place(i) - Vec3{0.5F, 0.0F, 0.0F}));
    }
    check(off < 1e-4F, QStringLiteral("what is pinned goes where the pin goes: %1 m off").arg(static_cast<double>(off)));
    check(held(after(studio, flag, 45), start) < held(moved, start) - 0.5F, "it falls when the pin lets go");

    // On its geometry, which is moved by keys.
    Set worn;
    const int shape = worn.mesh(2.0F, {0.0F, 1.0F, 0.0F}, {0.6F, 1.0F, 0.4F}, 90.0F);
    worn.object(DeformableKind::Cloth, shape, {});
    worn.pin(DeformablePinPlace::Box, {0.0F, 1.2F, 0.0F}, {2.0F, 0.02F, 0.1F}, {{P::To, 1.0F}});
    worn.key(shape, 2, {{0, 0.0F}, {10, 0.4F}});
    const Bent first = after(studio, worn, 0);
    const Bent then = after(studio, worn, 12);
    off = 0.0F;
    for (std::size_t i = 0; i < first.points(); ++i) {
        if (first.place(i).y > 1.199F) off = std::max(off, length(then.place(i) - first.place(i) - Vec3{0.0F, 0.0F, 0.4F}));
    }
    check(off < 1e-4F, QStringLiteral("and with its animated geometry: %1 m off").arg(static_cast<double>(off)));

    // A ball on a rope: it hangs, pulls with its weight, and tears it if that is too much.
    const auto ball = [&](float tear) {
        Set rope({{X::Substeps, 40.0F}});
        rope.rope({0.0F, 2.0F, 0.0F}, {0.0F, 1.0F, 0.0F}, {{D::Tear, tear}, {D::Detail, 0.05F}, {D::Line, 0.05F}});
        rope.pin(DeformablePinPlace::Start, {}, {0.1F, 0.1F, 0.1F});
        rope.pin(DeformablePinPlace::End, {}, {0.1F, 0.1F, 0.1F}, {{P::To, 2.0F}});
        rope.body(true, {0.0F, 0.9F, 0.0F}, 0.2F, 500.0F);
        return rope;
    };
    const float weight = 500.0F * 4.18879F * 0.001F * 9.81F;
    const Bent hangs = after(studio, ball(0.0F), 50);
    float pull = 0.0F;
    for (int step = 40; step < 50; ++step) pull += after(studio, ball(0.0F), step).pull(3) * 0.1F;
    std::printf("  a ball of %.1f N on a rope pulls with %.1f N, %.4f m lower, %.3f m/s\n", static_cast<double>(weight), static_cast<double>(pull), static_cast<double>(0.9F - hangs.bodies->motions[0].centre.y),
                static_cast<double>(length(hangs.bodies->motions[0].velocity)));
    check(std::abs(pull - weight) < 0.15F * weight && std::abs(0.9F - hangs.bodies->motions[0].centre.y) < 0.05F, "a rope bears a ball");
    check(after(studio, ball(3.0F * weight), 40).bodies->motions[0].centre.y > 0.8F, "one that is strong enough holds");
    const Bent torn = after(studio, ball(0.6F * weight), 40);
    const RigidMotion rests = after(studio, ball(0.0F), 118).bodies->motions[0];
    check(length(rests.velocity) < 0.002F && length(rests.spin) < 0.05F, "for long, and nothing swings up");
    check(torn.bodies->motions[0].centre.y < -1.0F, "a weak one tears");
    int gaps = 0;
    for (std::size_t rod = 0; rod + 1 < torn.points(true); ++rod) gaps += torn.pull(rod) < 0.0F ? 1 : 0;
    check(gaps >= 1 && gaps < 6, QStringLiteral("at a few places: %1").arg(gaps));
    (void)cloth;
}

// A ball falls until its rope is tight: that throws it back no higher than it was. The rope is
// thick, lies on the ball while it is slack, and turns a small one fast.
void testJerk(Studio& studio) {
    struct Case { float edge, density, line, pull, substeps, side; };
    constexpr float Fall = 1.0F; // rope that is slack
    for (const Case& c : {Case{0.2F, 500.0F, 0.05F, 50000.0F, 40.0F, 0.0F}, Case{0.2F, 500.0F, 0.05F, 50000.0F, 90.0F, 0.0F}, Case{0.84F, 1100.0F, 9.0F, 4.0e6F, 90.0F, 0.0F},
                          Case{0.84F, 4000.0F, 25.0F, 1.2e7F, 90.0F, 0.0F}, Case{0.84F, 4000.0F, 25.0F, 1.2e7F, 90.0F, 1.0F}}) {
        Set rope({{X::Substeps, c.substeps}});
        const Vec3 end{c.side, 3.0F, 0.0F};
        rope.rope({0.0F, 4.0F, 0.0F}, end, {{D::Length, 1.0F + Fall}, {D::Detail, 0.1F}, {D::Line, c.line}, {D::Radius, 0.03F}, {D::Pull, c.pull}});
        rope.pin(DeformablePinPlace::Start, {}, {0.1F, 0.1F, 0.1F});
        rope.pin(DeformablePinPlace::End, {}, {0.1F, 0.1F, 0.1F}, {{P::To, 2.0F}});
        rope.body(true, end - Vec3{0.0F, 0.5F * c.edge, 0.0F}, c.edge, c.density);
        const float from = end.y - 0.5F * c.edge;
        float highest = -1e9F; // after the first jerk
        float left = -1e9F;    // of its energy, in metres it could rise, in the end
        for (int step = 14; step < 96; ++step) {
            const RigidMotion now = after(studio, rope, step).bodies->motions[0];
            highest = std::max(highest, now.centre.y - from);
            if (step >= 72) left = std::max(left, now.centre.y - from + 0.5F * dot(now.velocity, now.velocity) / 9.81F);
        }
        std::printf("  %.1f kg fall %.1f m into a rope: back up to %.2f m, in the end %.2f\n", static_cast<double>(c.density * 0.5236F * c.edge * c.edge * c.edge), static_cast<double>(Fall),
                    static_cast<double>(highest), static_cast<double>(left));
        check(highest < -0.2F && left < -0.2F, "a rope that gets tight gives less than it takes");
    }
}

// A ball that swings into a wall of glued pieces: whatever it breaks, it never has more
// energy than it started with, and no piece gets faster than it was.
void testWrecking(Studio& studio) {
    const Vec3 hook{-0.35F, 4.7F, 0.0F};
    const Vec3 way{-std::sin(1.15F), -std::cos(1.15F), 0.0F};
    const Vec3 end = hook + way * 3.3F;
    Set set({{X::Substeps, 90.0F}});
    set.rope(hook, end, {{D::Detail, 0.1F}, {D::Line, 9.0F}, {D::Radius, 0.03F}, {D::Pull, 3.0e6F}});
    set.pin(DeformablePinPlace::Start, {}, {0.1F, 0.1F, 0.1F});
    set.pin(DeformablePinPlace::End, {}, {0.1F, 0.1F, 0.1F}, {{P::To, 2.0F}});
    const int ball = set.body(true, end + way * 0.42F, 0.84F, 2000.0F);
    const int wall = set.body(false, {0.65F, 1.1F, 0.0F}, 1.0F, 900.0F, {0.24F, 2.2F, 3.4F});
    const int cut = addNode(set.stack, "simulation.voronoiFracture", set.subnet);
    const int glue = addNode(set.stack, "simulation.rigidConstraint", set.subnet);
    set.change(ball, {{RigidObjectValues::Group, 2.0F}});
    set.change(cut, {{FractureValues::Pieces, 320.0F}});
    set.change(glue, {{RigidConstraintValues::BreakImpulse, 4.0F}});
    set.change(set.bodies, {{RigidSolverValues::Ground, 1.0F}, {RigidSolverValues::Substeps, 4.0F}});
    require(set.stack.connect(wall, cut) && set.stack.connect(cut, glue) && set.stack.connect(glue, ball) && set.stack.connect(ball, set.bodies), "a wall and a ball");
    float most = 0.0F;
    float fastest = 0.0F;
    std::size_t bodies = 0;
    for (int step = 0; step < 96; ++step) {
        const std::vector<RigidMotion> motions = after(studio, set, step).bodies->motions;
        most = std::max(most, motions.back().centre.y + 0.5F * dot(motions.back().velocity, motions.back().velocity) / 9.81F);
        for (const RigidMotion& one : motions) fastest = std::max(fastest, length(one.velocity));
        bodies = motions.size();
    }
    const float start = (end + way * 0.42F).y;
    std::printf("  a ball of 620 kg from %.2f m breaks a wall into %zu bodies: never more than %.2f m, the fastest %.1f m/s\n", static_cast<double>(start), bodies, static_cast<double>(most), static_cast<double>(fastest));
    check(bodies > 40 && most < 1.05F * start && fastest < 14.0F, "it breaks and nothing swings up");
}

// --- with rigid bodies, with each other ------------------------------------------------------

void testBodies(Studio& studio) {
    { // a ball in a cloth that hangs at its rim
        Set net({{X::Substeps, 100.0F}});
        net.sheet({0.0F, 1.0F, 0.0F}, 1.0F, 1.0F, {{D::Stretch, 3000.0F}, {D::Damping, 4.0F}, {D::Sheet, 0.5F}});
        for (const float side : {-0.5F, 0.5F}) {
            net.pin(DeformablePinPlace::Box, {side, 1.0F, 0.0F}, {0.02F, 0.1F, 2.0F});
            net.pin(DeformablePinPlace::Box, {0.0F, 1.0F, side}, {2.0F, 0.1F, 0.02F});
        }
        net.change(net.body(true, {0.0F, 1.4F, 0.0F}, 0.24F, 500.0F), {{RigidObjectValues::LinearDamping, 0.5F}});
        check(isTwoWay(*simulationAt(net.stack, net.subnet, contextAt(3))->now), "each feels the other");
        float lowest = 1e9F;
        float highest = -1e9F; // after it was caught
        float ends[2] = {1e9F, -1e9F};
        for (int step = 4; step <= 120; step += 2) {
            const float y = after(studio, net, step).bodies->motions[0].centre.y;
            lowest = std::min(lowest, y);
            if (step >= 12) highest = std::max(highest, y);
            if (step >= 90) ends[0] = std::min(ends[0], y), ends[1] = std::max(ends[1], y);
        }
        const Bent still = after(studio, net, 120);
        const RigidMotion ball = still.bodies->motions[0];
        float nearest = 1e9F;
        for (std::size_t i = 0; i < still.points(); ++i) nearest = std::min(nearest, length(still.place(i) - ball.centre));
        std::printf("  a ball of 3.6 kg falls from 1.400 m into a cloth: down to %.3f m, back up to %.3f, in the end between %.3f and %.3f; cloth %.1f mm off its skin\n", static_cast<double>(lowest),
                    static_cast<double>(highest), static_cast<double>(ends[0]), static_cast<double>(ends[1]), static_cast<double>(nearest - 0.12F) * 1000.0);
        check(lowest > 0.75F && std::abs(ball.centre.x) < 0.3F && std::abs(ball.centre.z) < 0.3F, "it is caught");
        check(highest < 1.35F, "nothing throws it higher than it came from");
        check(ends[1] - ends[0] < 0.5F * (highest - lowest), "it swings less and less");
        check(nearest > 0.12F, "the cloth stays off it");
    }
    { // a crate on a cushion
        Set bed({{X::Substeps, 40.0F}, {X::Ground, 1.0F}});
        const int cushion = bed.object(DeformableKind::Solid, bed.mesh(1.0F, {0.0F, 0.15F, 0.0F}, {0.8F, 0.3F, 0.8F}), {{D::Detail, 0.06F}, {D::Young, 15000.0F}, {D::Density, 100.0F}, {D::Damping, 1.0F}});
        bed.body(false, {0.0F, 0.75F, 0.0F}, 0.3F, 400.0F);
        const RigidMotion lies = after(studio, bed, 120).bodies->motions[0];
        const float into = 0.3F + 0.15F - lies.centre.y;
        const float wanted = 400.0F * 0.027F * 9.81F / 0.09F / 15000.0F * 0.3F; // if only what is under it gave way
        std::printf("  a crate goes %.1f mm into a cushion (%.1f if only what is under it gave way), %.4f m/s\n", static_cast<double>(into) * 1000.0, static_cast<double>(wanted) * 1000.0,
                    static_cast<double>(length(lies.velocity)));
        check(into > -0.02F && into < 1.3F * wanted && length(lies.velocity) < 0.08F, "it is borne");
        bed.change(bed.solver, {{X::Push, 0.0F}});
        check(after(studio, bed, 40).bodies->motions[0].centre.y < 0.0F, "without a push it falls through");
        (void)cushion;
    }
    { // a plank far from the middle of the world, on a rope at one of its ends: it hangs down below that
        Set swing({{X::Substeps, 40.0F}});
        swing.rope({3.0F, 2.0F, 1.0F}, {3.0F, 1.5F, 1.0F}, {{D::Detail, 0.05F}, {D::Line, 0.1F}});
        swing.pin(DeformablePinPlace::Start, {}, {0.1F, 0.1F, 0.1F});
        swing.pin(DeformablePinPlace::End, {}, {0.1F, 0.1F, 0.1F}, {{P::To, 2.0F}});
        const int plank = swing.body(false, {3.15F, 1.47F, 1.0F}, 1.0F, 500.0F, {0.4F, 0.06F, 0.06F});
        swing.change(plank, {{RigidObjectValues::AngularDamping, 2.0F}, {RigidObjectValues::LinearDamping, 1.0F}});
        const RigidMotion hangs = after(studio, swing, 120).bodies->motions[0];
        const Vec3 along = transformPoint(hangs.place(), {3.35F, 1.47F, 1.0F}) - transformPoint(hangs.place(), {2.95F, 1.47F, 1.0F});
        std::printf("  a plank on a rope at its end: %.1f degrees off the plumb line, its middle %.1f mm beside the rope\n", std::acos(std::min(-static_cast<double>(normalized(along).y), 1.0)) * 57.2958,
                    1000.0 * std::hypot(static_cast<double>(hangs.centre.x - 3.0F), static_cast<double>(hangs.centre.z - 1.0F)));
        check(along.y < -0.38F && std::abs(hangs.centre.x - 3.0F) < 0.04F && std::abs(hangs.centre.z - 1.0F) < 0.04F, "it hangs down from where it is held");
    }
    { // two sheets, one on the other, on a ball that does not move
        Set piled({{X::Substeps, 30.0F}});
        piled.sheet({0.0F, 1.0F, 0.0F}, 0.6F, 0.6F, {{D::Detail, 0.03F}});
        piled.sheet({0.0F, 1.1F, 0.0F}, 0.6F, 0.6F, {{D::Detail, 0.03F}, {D::Group, 2.0F}});
        const int ball = piled.body(true, {0.0F, 0.6F, 0.0F}, 0.5F, 500.0F);
        piled.change(ball, {{RigidObjectValues::Kind, 1.0F}});
        const Bent lies = after(studio, piled, 40);
        const std::size_t half = lies.points() / 2;
        float nearest = 1e9F;
        float inner = 1e9F;
        for (std::size_t i = 0; i < half; ++i) {
            inner = std::min(inner, length(lies.place(i) - Vec3{0.0F, 0.6F, 0.0F}));
            for (std::size_t j = half; j < lies.points(); ++j) nearest = std::min(nearest, length(lies.place(i) - lies.place(j)));
        }
        std::printf("  two sheets on a ball: %.1f mm apart, %.1f mm off the ball\n", static_cast<double>(nearest) * 1000.0, static_cast<double>(inner - 0.25F) * 1000.0);
        check(nearest > 0.012F && inner > 0.255F, "they do not go through each other nor the ball");
        check(lies.mean().y > 0.45F, "they lie on it");
    }
}

// --- again ---------------------------------------------------------------------------------

Set manifold() { // some of all
    Set all({{X::Ground, 1.0F}, {X::Wind, 2.0F}});
    all.sheet({0.0F, 1.0F, 0.0F}, 0.8F, 0.8F, {{D::Detail, 0.03F}});
    all.pin(DeformablePinPlace::Sphere, {-0.4F, 1.0F, -0.4F}, {0.1F, 0.1F, 0.1F});
    all.rope({0.8F, 1.2F, 0.0F}, {0.8F, 0.2F, 0.0F}, {});
    all.cube({-0.9F, 0.4F, 0.0F}, 0.3F, {{D::Detail, 0.06F}});
    all.body(true, {0.0F, 1.4F, 0.0F}, 0.3F, 300.0F);
    return all;
}

void testSame(Studio& studio, const std::shared_ptr<VulkanContext>& context) {
    const Set all = manifold();
    const std::vector<float> there = after(studio, all, 20).floats;
    const std::vector<float> on = after(studio, all, 40).floats;
    const auto same = [](const std::vector<float>& a, const std::vector<float>& b) { return a.size() == b.size() && std::memcmp(a.data(), b.data(), a.size() * 4) == 0; };
    check(same(there, after(studio, all, 20).floats), "going back gives the same bits");
    Studio fresh(context);
    check(same(on, after(fresh, all, 40).floats), "so does starting over");

    // Again and again: a driver that optimised the passes meanwhile may not round otherwise.
    int others = 0;
    for (int turn = 0; turn < 24; ++turn) {
        Studio one(context);
        others += same(there, after(one, all, 20).floats) ? 0 : 1;
    }
    check(others == 0, QStringLiteral("nor does it change with time: %1 of 24").arg(others));
    // Baked it is the same.
    Set baked = manifold();
    set(baked.stack, baked.subnet, SubnetValues::End, 12.0F);
    const std::uint64_t identity = simulationAt(baked.stack, baked.subnet, contextAt(0))->identity;
    QString error;
    require(studio.store.begin(identity, &error), error);
    std::vector<float> solved;
    for (int step = 0; step <= 12; ++step) {
        std::size_t node = 0;
        const auto recipe = baked.stack.simulationOf(baked.subnet, contextAt(step), &node);
        SimulationFrame frame;
        RigidFrameHandle bodies;
        require(studio.frames->simulate(*recipe, node, {}, &frame, &bodies, &error) && studio.store.write(identity, frame, &error) && studio.store.writeBodies(identity, *bodies, &error), error);
        solved = std::move(frame.deformer);
    }
    require(studio.store.finish({identity, 12, QString(), false, 0, true}, &error), error);
    const auto loaded = studio.store.load(identity, 12, &error);
    check(loaded && same(loaded->deformer, solved), "a bake keeps the bits");
    const SimulationMeshesHandle shown = meshesAt(studio, baked, 12);
    studio.store.remove(identity);
    const SimulationMeshesHandle live = meshesAt(fresh, baked, 12);
    require(shown->deformables.size() == 3 && live->deformables.size() == 3, "three meshes");
    for (std::size_t i = 0; i < 3; ++i) {
        check(shown->deformables[i].mesh && live->deformables[i].mesh && shown->deformables[i].mesh->positions == live->deformables[i].mesh->positions, "and is seen the same");
    }
}

// Three things that bend as an Alembic file: each a mesh of its own, bit by bit.
void testExport(Studio& studio) {
#if defined(FX_WITH_ALEMBIC)
    namespace Geom = Alembic::AbcGeom;
    const Set all = manifold();
    QTemporaryDir directory;
    const QString path = directory.filePath(QStringLiteral("cloth.abc"));
    QString error;
    std::vector<SimulationMeshesHandle> made;
    SurfaceSequence file;
    require(file.begin(path, 25.0, 2, &error), error);
    for (int step = 0; step < 4; ++step) {
        made.push_back(meshesAt(studio, all, step * 3));
        require(file.add(*made.back(), &error), error);
    }
    require(file.finish(&error), error);
    std::ifstream stream(std::filesystem::path(path.toStdU16String()), std::ios::binary);
    const Alembic::Abc::IArchive archive(Alembic::AbcCoreOgawa::ReadArchive(std::vector<std::istream*>{&stream})(std::string()), Alembic::Abc::kWrapExisting);
    for (std::size_t i = 0; i < 3; ++i) {
        const Geom::IPolyMesh mesh(archive.getTop(), "deformable" + std::to_string(i + 1));
        const Geom::IPolyMeshSchema& schema = mesh.getSchema();
        require(schema.getNumSamples() == 4, "four frames");
        check(std::abs(schema.getTimeSampling()->getSampleTime(0) - 2.0 / 25.0) < 1e-9, "from the frame it begins with");
        for (std::size_t frame = 0; frame < 4; ++frame) {
            const MovingMesh& wanted = made[frame]->deformables[i];
            const Geom::IPolyMeshSchema::Sample sample = schema.getValue(Alembic::Abc::ISampleSelector(static_cast<Alembic::Abc::index_t>(frame)));
            const std::size_t floats = wanted.mesh->positions.size();
            require(sample.getPositions()->size() * 3 == floats && sample.getFaceIndices()->size() == wanted.mesh->indices.size() && sample.getVelocities() &&
                        sample.getVelocities()->size() * 3 == floats, "all of it is there");
            check(std::memcmp(sample.getPositions()->get(), wanted.mesh->positions.data(), floats * 4) == 0 && std::memcmp(sample.getVelocities()->get(), wanted.velocities.data(), floats * 4) == 0,
                  "places and speeds bit by bit");
        }
    }
#else
    (void)studio;
#endif
}

// --- seen, and what it costs ------------------------------------------------------------------

void testSeen(Studio& studio) {
    Set all = manifold();
    const int light = fxtest::add(all.stack, "scene3d.light", {{"intensity", 3.0F}, {"rotateX", -40.0F}, {"rotateY", 40.0F}});
    const int camera = fxtest::add(all.stack, "scene3d.camera", {{"translateY", 1.0F}, {"translateZ", 3.0F}, {"rotateX", -8.0F}});
    const int view = addNode(all.stack, "scene3d.merge");
    const int both = addNode(all.stack, "scene3d.merge");
    require(all.stack.connect(outputOf(all.subnet, SimulationOutput::Particles), both) && all.stack.connect(light, both, EffectPorts::Second) && all.stack.connect(both, view) &&
                all.stack.connect(camera, view, EffectPorts::Second), "in the light");
    require(all.stack.disconnect(all.output, EffectPorts::Mask), "the deformables alone");
    for (int engine = 0; engine < 2; ++engine) {
        const int render = fxtest::add(all.stack, "scene3d.render", {{"engine", static_cast<float>(engine)}, {"pathSamples", 16.0F}});
        require(all.stack.connect(view, render), "a picture of it");
        const QImage seen = studio.picture(all.stack, render, contextAt(20));
        int covered = 0;
        for (int y = 0; y < seen.height(); ++y) {
            const auto* row = reinterpret_cast<const float*>(seen.constScanLine(y));
            for (int x = 0; x < seen.width(); ++x) covered += row[x * 4 + 3] > 0.5F ? 1 : 0;
        }
        const double share = static_cast<double>(covered) / (seen.width() * seen.height());
        std::printf("  %s: %.1f %% of the picture\n", engine == 0 ? "rasterizer" : "path tracer", share * 100.0);
        check(share > 0.02 && share < 0.6 && mostOf(seen, 0) > 0.05F, engine == 0 ? "they are seen" : "the path tracer sees them");
    }

    // What it costs.
    Set large({{X::Substeps, 20.0F}});
    large.sheet({0.0F, 2.0F, 0.0F}, 3.0F, 3.0F, {{D::Detail, 0.011F}, {D::Thickness, 0.005F}});
    const int ball = large.body(true, {0.0F, 1.2F, 0.0F}, 1.0F, 500.0F);
    large.change(ball, {{RigidObjectValues::Kind, 1.0F}});
    QElapsedTimer clock;
    clock.start();
    const Bent start = after(studio, large, 0);
    const double made = static_cast<double>(clock.elapsed());
    const Bent more = after(studio, large, 30);
    std::printf("  %zu points of cloth: made in %.0f ms, %.1f ms a step with 20 parts\n", start.points(), made, more.milliseconds / 30.0);
    check(start.points() > 50000 && more.milliseconds / 30.0 < 250.0, "a dense cloth takes less than a quarter of a second a step");
}

} // namespace

void testDeformers(const std::shared_ptr<VulkanContext>& context) {
    Studio studio(context);
    testStatics(studio);
    testOutside(studio);
    testPins(studio);
    testJerk(studio);
    testWrecking(studio);
    testBodies(studio);
    testSame(studio, context);
    testExport(studio);
    testSeen(studio);
}
