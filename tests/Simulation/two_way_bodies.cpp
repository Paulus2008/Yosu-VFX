// Rigid bodies and what flows round them, from the nodes on: wind and a front against
// numbers worked out by hand, wood and stone in water, and that the same steps give the
// same bits, whichever way somebody gets there and whoever asks without waiting.

#include "two_way_bodies.h"

#include "SimulationStudio.h"

#include "backend/Scene3D/Graph/SceneParameters.h"
#include "backend/Simulation/Rigid/RigidFlow.h"

#include <QElapsedTimer>
#include <QThread>

#include <cmath>

using namespace fxtest;
using namespace simstudio;

namespace {

// One cube without gravity over no ground, in a volume or a liquid.
struct Scene {
    EffectStack stack;
    int subnet = 0;
    int output = 0;
    int input = 0;
    int solver = 0; // of the bodies
    int last = 0;   // what goes into it

    Scene() {
        subnet = addNode(stack, "simulation.subnet");
        output = inside(stack, subnet, "simulation.output");
        input = inside(stack, subnet, "simulation.input");
        stack.remove(stack.indexOfNode(inside(stack, subnet, "simulation.particleEmitter")));
        solver = addNode(stack, "simulation.rigidSolver", subnet);
        require(stack.connect(solver, output, EffectPorts::Mask), "bodies are shown");
        set(stack, solver, RigidSolverValues::Ground, 0.0F);
        set(stack, solver, RigidSolverValues::Gravity + 1, 0.0F);
    }
    // One cube, or several: every part of the scene is a body.
    int cubes(const std::vector<Vec3>& places, float edge, float density) {
        int scene = 0;
        for (const Vec3& place : places) {
            const int mesh = addNode(stack, "scene3d.mesh");
            set(stack, mesh, SceneValues::MeshSource, 1.0F);
            const float at[3] = {place.x, place.y, place.z};
            for (int axis = 0; axis < 3; ++axis) {
                set(stack, mesh, axis, at[axis]);
                set(stack, mesh, SceneValues::ScaleX + axis, edge);
            }
            if (scene != 0) {
                const int merge = addNode(stack, "scene3d.merge");
                require(stack.connect(scene, merge) && stack.connect(mesh, merge, EffectPorts::Second), "one more");
                scene = merge;
            } else {
                scene = mesh;
            }
        }
        const int object = addNode(stack, "simulation.rigidObject", subnet);
        set(stack, object, RigidObjectValues::Packed, 1.0F);
        set(stack, object, RigidObjectValues::Density, density);
        set(stack, object, RigidObjectValues::LinearDamping, 0.0F);
        set(stack, object, RigidObjectValues::AngularDamping, 0.0F);
        require(stack.connect(scene, subnet) && stack.connect(input, object, EffectPorts::Second) && stack.connect(object, solver), "a body");
        return object;
    }
    int volume(float size, const char* source, float push) {
        const int feed = addNode(stack, source, subnet);
        const int smoke = addNode(stack, "simulation.volumeSolver", subnet);
        for (int axis = 0; axis < 3; ++axis) {
            set(stack, smoke, SolverValues::Centre + axis, 0.0F);
            set(stack, smoke, SolverValues::Size + axis, size);
        }
        set(stack, smoke, SolverValues::Resolution, 0.0F);
        for (const int still : {SolverValues::Buoyancy, SolverValues::Weight, SolverValues::Vorticity, SolverValues::Turbulence, SolverValues::Floor, SolverValues::Dissipation}) {
            set(stack, smoke, still, 0.0F);
        }
        set(stack, smoke, SolverValues::Push, push);
        require(stack.connect(feed, smoke) && stack.connect(solver, smoke, EffectPorts::Second) && stack.connect(smoke, output, EffectPorts::Second), "a volume round them");
        return feed;
    }
};
RigidFrameHandle solved(Studio& studio, const EffectStack& stack, int subnet, int step, SimulationFrame* flows = nullptr) {
    std::size_t node = 0;
    const auto recipe = stack.simulationOf(subnet, contextAt(step), &node);
    require(recipe != nullptr, "there is a simulation");
    SimulationFrame frame;
    RigidFrameHandle bodies;
    QString error;
    require(studio.frames->simulate(*recipe, node, {}, flows ? flows : &frame, &bodies, &error), error);
    require(bodies != nullptr, "it has bodies");
    return bodies;
}
RigidFrameHandle solved(Studio& studio, const Scene& scene, int step) { return solved(studio, scene.stack, scene.subnet, step); }

// Air of 8 m/s all round a light cube: v' = c (u - v)^2.
void testWind(Studio& studio) {
    constexpr float Edge = 0.4F;
    constexpr float Density = 6.0F;
    constexpr float Wind = 8.0F;
    Scene scene;
    scene.cubes({{-1.0F, 0.0F, 0.0F}}, Edge, Density);
    const int source = scene.volume(4.0F, "simulation.volumeSource", 1.0F);
    const float box[3] = {3.6F, 2.4F, 2.4F};
    for (int axis = 0; axis < 3; ++axis) {
        set(scene.stack, source, SourceValues::Position + axis, 0.0F);
        set(scene.stack, source, SourceValues::Size + axis, box[axis]);
    }
    set(scene.stack, source, SourceValues::Shape, 0.0F);
    set(scene.stack, source, SourceValues::Noise, 0.0F);
    set(scene.stack, source, SourceValues::Velocity, Wind);
    constexpr int Steps = 8;
    const RigidFrameHandle carried = solved(studio, scene, Steps);
    const float c = 0.5F * 1.2F * 1.1F * 1.5F * Edge * Edge / (Density * Edge * Edge * Edge); // three sides of six
    const float seconds = static_cast<float>(Steps - 1) / 25.0F; // the first step has no wind yet
    const float wanted = Wind - Wind / (1.0F + c * Wind * seconds);
    const Vec3 v = carried->motions[0].velocity;
    std::printf("  wind of 8 m/s: %.2f m/s after %d steps, worked out %.2f\n", static_cast<double>(v.x), Steps, static_cast<double>(wanted));
    check(std::abs(v.x - wanted) < 0.15F * wanted && std::abs(v.y) + std::abs(v.z) < 0.1F * wanted, "wind takes a light cube along as fast as worked out");

    // As before without Push: old projects, which do not know it, among them.
    Scene still;
    still.cubes({{-1.0F, 0.0F, 0.0F}}, Edge, Density);
    still.volume(4.0F, "simulation.volumeSource", 0.0F);
    check(!isTwoWay(*simulationAt(still.stack, still.subnet, contextAt(3))->now) && isTwoWay(*simulationAt(scene.stack, scene.subnet, contextAt(3))->now), "only one with a push needs both");
    check(length(solved(studio, still, 5)->motions[0].velocity) == 0.0F, "without it nothing moves them");
}

// A front hurls crates apart, all alike, and what is glued comes off.
void testFront(Studio& studio) {
    Scene scene;
    constexpr float Away = 0.9F;
    scene.cubes({{Away, 0, 0}, {-Away, 0, 0}, {0, Away, 0}, {0, -Away, 0}, {0, 0, Away}, {0, 0, -Away}}, 0.2F, 100.0F);
    const int front = scene.volume(4.0F, "simulation.shockwave", 1.0F);
    set(scene.stack, front, ShockwaveValues::Start, 0.08F); // the second step
    set(scene.stack, front, ShockwaveValues::Speed, 20.0F);
    set(scene.stack, front, ShockwaveValues::Strength, 120.0F);
    set(scene.stack, front, ShockwaveValues::Reach, 3.0F);
    const RigidFrameHandle before = solved(studio, scene, 3);
    const RigidFrameHandle after = solved(studio, scene, 8);
    float slowest = 1e9F;
    float fastest = 0.0F;
    bool apart = true;
    bool still = true;
    for (std::size_t i = 0; i < 6; ++i) {
        still = still && length(before->motions[i].velocity) < 1e-3F;
        const Vec3 way = before->motions[i].centre * (1.0F / length(before->motions[i].centre));
        const float speed = dot(after->motions[i].velocity, way);
        slowest = std::min(slowest, speed);
        fastest = std::max(fastest, speed);
        apart = apart && speed > 0.95F * length(after->motions[i].velocity);
    }
    std::printf("  a front of 120 m/s: crates fly at %.2f to %.2f m/s\n", static_cast<double>(slowest), static_cast<double>(fastest));
    check(still, "nothing moves before it is there");
    check(apart && slowest > 0.5F, "then all fly away from it");
    check(fastest < 1.25F * slowest, "on all sides alike");

    const auto piecesAfter = [&](float strength) {
        Scene glued;
        const int object = glued.cubes({{0.7F, 0.0F, 0.0F}}, 0.6F, 600.0F);
        const int fracture = addNode(glued.stack, "simulation.voronoiFracture", glued.subnet);
        const int glue = addNode(glued.stack, "simulation.rigidConstraint", glued.subnet);
        set(glued.stack, fracture, FractureValues::Pieces, 20.0F);
        set(glued.stack, glue, RigidConstraintValues::BreakImpulse, 0.1F);
        require(glued.stack.connect(object, fracture) && glued.stack.connect(fracture, glue) && glued.stack.connect(glue, glued.solver), "a wall of pieces");
        const int wave = glued.volume(4.0F, "simulation.shockwave", 1.0F);
        set(glued.stack, wave, ShockwaveValues::Speed, 20.0F);
        set(glued.stack, wave, ShockwaveValues::Strength, strength);
        set(glued.stack, wave, ShockwaveValues::Reach, 3.0F);
        return solved(studio, glued, 6)->layout->bodies.size();
    };
    const std::size_t gentle = piecesAfter(5.0F);
    const std::size_t hard = piecesAfter(200.0F);
    check(gentle == 1 && hard > 5, QStringLiteral("a hard one tears glue: %1 bodies, a gentle one %2").arg(hard).arg(gentle));
}

struct Pool : Scene {
    explicit Pool(const std::vector<Vec3>& places, float density, float push = 1.0F, float separation = 0.03F) {
        set(stack, solver, RigidSolverValues::Gravity + 1, -9.81F);
        set(stack, solver, RigidSolverValues::Ground, 1.0F);
        cubes(places, 0.3F, density);
        const int source = addNode(stack, "simulation.liquidSource", subnet);
        const int liquid = addNode(stack, "simulation.liquidSolver", subnet);
        const float size[3] = {1.2F, 1.2F, 1.2F};
        const float filled[3] = {1.2F, 0.6F, 1.2F};
        for (int axis = 0; axis < 3; ++axis) {
            set(stack, liquid, LiquidSolverValues::Size + axis, size[axis]);
            set(stack, source, LiquidSourceValues::Size + axis, filled[axis]);
            set(stack, source, LiquidSourceValues::Position + axis, axis == 1 ? 0.3F : 0.0F);
        }
        set(stack, liquid, LiquidSolverValues::Centre + 1, 0.6F);
        set(stack, liquid, LiquidSolverValues::Separation, separation);
        set(stack, liquid, LiquidSolverValues::Push, push);
        require(stack.connect(source, liquid) && stack.connect(solver, liquid, EffectPorts::Second) && stack.connect(liquid, output, EffectPorts::Liquid), "a pool");
    }
};

// Wood of half the density of water lies half in it, stone on the ground.
void testFloating(Studio& studio) {
    const Pool wood({{0.0F, 0.75F, 0.0F}}, 500.0F);
    const Pool stone({{0.0F, 0.75F, 0.0F}}, 2600.0F);
    const Pool dry({{0.0F, 0.75F, 0.0F}}, 500.0F, 0.0F);
    double mean = 0.0;
    float low = 1e9F;
    float high = -1e9F;
    constexpr int From = 60;
    constexpr int Until = 90;
    for (int step = From; step < Until; ++step) {
        const float y = solved(studio, wood, step)->motions[0].centre.y;
        mean += static_cast<double>(y) / (Until - From);
        low = std::min(low, y);
        high = std::max(high, y);
    }
    // The pool is 0.6 m deep, and rises by the half of the cube that is in it.
    const double surface = 0.6 + 0.5 * 0.3 * 0.3 * 0.3 / (1.2 * 1.2);
    std::printf("  wood floats at %.3f m (%.3f to %.3f), the water at %.3f\n", mean, static_cast<double>(low), static_cast<double>(high), surface);
    check(std::abs(mean - surface) < 0.05, "wood floats half under water");
    check(high - low < 0.12F, "and comes to rest");
    const float ground = solved(studio, stone, 60)->motions[0].centre.y;
    check(std::abs(ground - 0.15F) < 0.03F, QStringLiteral("stone lies on the ground: %1 m").arg(ground));
    const float through = solved(studio, dry, 60)->motions[0].centre.y;
    check(std::abs(through - 0.15F) < 0.03F, QStringLiteral("so does wood nothing carries: %1 m").arg(through));
}

// Bit by bit, on the way there, back, in another studio, and through a bake.
void testSame(Studio& studio) {
    const Pool pool({{0.1F, 0.8F, 0.05F}}, 400.0F, 1.0F, 0.04F);
    const RigidFrameHandle there = solved(studio, pool, 30);
    const RigidFrameHandle early = solved(studio, pool, 13);
    check(solved(studio, pool, 30)->sameMotion(*there), "there again: the same bits");
    Studio other(VulkanContext::shared(nullptr));
    check(solved(other, pool, 13)->sameMotion(*early) && solved(other, pool, 30)->sameMotion(*there), "another run gives the same");

    // The 3D view does not wait, and gets the same.
    Studio slow(VulkanContext::shared(nullptr));
    std::size_t node = 0;
    const auto recipe = pool.stack.simulationOf(pool.subnet, contextAt(30), &node);
    SimulationSource& source = slow.frames->simulations();
    RigidFrameHandle shown;
    QElapsedTimer timer;
    timer.start();
    double worst = 0.0;
    bool done = false;
    while (!done && timer.elapsed() < 30000) {
        QElapsedTimer one;
        one.start();
        done = source.bodies(*recipe->nodes[node].simulation, {}, false, &shown);
        worst = std::max(worst, static_cast<double>(one.nsecsElapsed()) * 1e-6);
        QThread::msleep(5);
    }
    std::printf("  30 steps of a pool with a body: %.0f ms, asking takes at most %.2f ms\n", static_cast<double>(timer.elapsed()), worst);
    check(done && shown && shown->sameMotion(*there), "who does not wait gets the same, later");
    check(worst < 5.0, QStringLiteral("and is not held up: %1 ms").arg(worst));
}

} // namespace

void testTwoWayBodies(const std::shared_ptr<VulkanContext>& context) {
    Studio studio(context);
    testWind(studio);
    testFront(studio);
    testFloating(studio);
    testSame(studio);
}
