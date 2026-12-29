// Sand and snow from the nodes on: how far a column runs out and how steep a heap stays,
// against experiments; wet walls that stand, snow that packs and breaks; what they do to
// rigid bodies; and that the same steps give the same bits.

#include "xpbd_granular_ocean_parts.h"

#include "SimulationLab.h"
#include "SimulationStudio.h"
#include "Support/GraphBuild.h"

#include "backend/Simulation/Rigid/RigidFlow.h"

#include "backend/Scene3D/Graph/SceneParameters.h"

#include <QElapsedTimer>

#include <cmath>
#include <tuple>

using namespace fxtest;
using namespace simstudio;

namespace {

namespace G = GranularSolverValues;

struct Heap {
    EffectStack stack;
    int subnet = 0;
    int output = 0;
    int input = 0;
    int solver = 0;
    int above = 0; // what the next source, force or obstacle goes into

    Heap(Vec3 size, float separation, GrainMaterial material = GrainMaterial::Sand) {
        subnet = addNode(stack, "simulation.subnet");
        output = inside(stack, subnet, "simulation.output");
        input = inside(stack, subnet, "simulation.input");
        stack.remove(stack.indexOfNode(inside(stack, subnet, "simulation.particleEmitter")));
        above = solver = addNode(stack, "simulation.granularSolver", subnet);
        require(stack.connect(solver, output), "sand is particles");
        change({{G::Material, static_cast<float>(material)}, {G::Centre + 1, size.y * 0.5F}, {G::Size, size.x}, {G::Size + 1, size.y}, {G::Size + 2, size.z}, {G::Separation, separation}});
        if (material == GrainMaterial::Snow) {
            change({{G::Density, 400.0F}, {G::Stiffness, 1.4e5F}});
        }
    }
    void change(std::initializer_list<std::pair<int, float>> values) {
        for (const auto& [index, value] : values) {
            set(stack, solver, index, value);
        }
    }
    int pour(LiquidShape shape, Vec3 at, Vec3 size) {
        const int source = addNode(stack, "simulation.liquidSource", subnet);
        const float places[3] = {at.x, at.y, at.z};
        const float sizes[3] = {size.x, size.y, size.z};
        set(stack, source, LiquidSourceValues::Shape, static_cast<float>(shape));
        for (int axis = 0; axis < 3; ++axis) {
            set(stack, source, LiquidSourceValues::Position + axis, places[axis]);
            set(stack, source, LiquidSourceValues::Size + axis, sizes[axis]);
        }
        require(stack.connect(source, above), "a source");
        above = source;
        return source;
    }
    // A ball or a cube that falls into it.
    void body(bool ball, Vec3 at, float edge, float density, Vec3 velocity = {}) {
        const int mesh = addNode(stack, "scene3d.mesh");
        set(stack, mesh, SceneValues::MeshSource, ball ? 3.0F : 1.0F);
        const float places[3] = {at.x, at.y, at.z};
        const float speeds[3] = {velocity.x, velocity.y, velocity.z};
        const int object = addNode(stack, "simulation.rigidObject", subnet);
        for (int axis = 0; axis < 3; ++axis) {
            set(stack, mesh, axis, places[axis]);
            set(stack, mesh, SceneValues::ScaleX + axis, edge);
            set(stack, object, RigidObjectValues::Velocity + axis, speeds[axis]);
        }
        set(stack, object, RigidObjectValues::Density, density);
        const int bodies = addNode(stack, "simulation.rigidSolver", subnet);
        require(stack.connect(mesh, subnet) && stack.connect(input, object, EffectPorts::Second) && stack.connect(object, bodies) && stack.connect(bodies, output, EffectPorts::Mask) &&
                    stack.connect(bodies, solver, EffectPorts::Second), "a body");
    }
};

struct Grains {
    std::vector<ParticleRecord> all;
    RigidFrameHandle bodies;
    double milliseconds = 0.0;

    template <typename Value>
    float share(double part, Value value) const { // of all, so many have less
        std::vector<float> values;
        for (const ParticleRecord& p : all) {
            values.push_back(value(p));
        }
        const auto at = values.begin() + static_cast<std::ptrdiff_t>(part * static_cast<double>(values.size() - 1));
        std::nth_element(values.begin(), at, values.end());
        return *at;
    }
    // Of a place: how high the grains lie there.
    float heightAt(float x, float z, float round) const {
        std::vector<float> heights;
        for (const ParticleRecord& p : all) {
            if (std::abs(p.x - x) < round && std::abs(p.z - z) < round) {
                heights.push_back(p.y);
            }
        }
        if (heights.empty()) {
            return 0.0F;
        }
        std::nth_element(heights.begin(), heights.begin() + static_cast<std::ptrdiff_t>(heights.size() / 50), heights.end(), std::greater<>());
        return heights[heights.size() / 50];
    }
    float fastest() const { return std::sqrt(share(0.99, [](const ParticleRecord& p) { return p.vx * p.vx + p.vy * p.vy + p.vz * p.vz; })); }
};
Grains after(Studio& studio, const Heap& heap, int step) {
    std::size_t node = 0;
    const auto recipe = heap.stack.simulationOf(heap.subnet, contextAt(step), &node);
    require(recipe != nullptr, "there is a simulation");
    Grains out;
    SimulationFrame frame;
    QString error;
    QElapsedTimer clock;
    clock.start();
    require(studio.frames->simulate(*recipe, node, {}, &frame, &out.bodies, &error), error);
    out.milliseconds = static_cast<double>(clock.nsecsElapsed()) * 1e-6;
    for (const ParticleBlock& block : frame.blocks) {
        for (std::int32_t i = 0; i < block.count; ++i) {
            const ParticleRecord p = block.at(i);
            if (p.alive()) {
                out.all.push_back(p);
            }
        }
    }
    return out;
}

void testFall(Studio& studio) {
    Heap heap({1.0F, 2.0F, 1.0F}, 0.02F);
    heap.pour(LiquidShape::Box, {0.0F, 1.5F, 0.0F}, {0.4F, 0.4F, 0.4F});
    const Grains start = after(studio, heap, 0);
    const Grains later = after(studio, heap, 10);
    const auto height = [](const ParticleRecord& p) { return p.y; };
    const float fell = start.share(0.5, height) - later.share(0.5, height);
    const float wanted = 0.5F * 9.81F * 0.4F * 0.4F;
    std::printf("  %zu grains (%.0f fit), fell %.4f m, worked out %.4f; %.1f ms a step\n", start.all.size(), std::pow(0.4 / 0.02, 3.0), static_cast<double>(fell), static_cast<double>(wanted),
                later.milliseconds / 10.0);
    check(start.all.size() == 8000 && later.all.size() == 8000, "a source is filled, and none gets lost");
    check(std::abs(fell - wanted) < 0.01F * wanted, "it falls as things fall");
}

// A round column as high as its radius is let go. Lube et al. 2004 and Lajeunesse et al. 2004
// find 1.24 radii of runout for the farthest grains of sand of about 30 degrees; here of 98 %.
void testColumn(Studio& studio) {
    constexpr float Radius = 0.2F;
    float before = 1e9F;
    for (const float angle : {20.0F, 30.0F, 40.0F}) {
        Heap heap({1.6F, 0.6F, 1.6F}, 0.0075F);
        heap.change({{G::Friction, angle}});
        heap.pour(LiquidShape::Nozzle, {0.0F, Radius * 0.5F, 0.0F}, {2.0F * Radius, Radius, 2.0F * Radius});
        const Grains rest = after(studio, heap, 40);
        const auto away = [](const ParticleRecord& p) { return std::sqrt(p.x * p.x + p.z * p.z); };
        const float reach = rest.share(0.98, away);
        const float slope = std::atan(rest.heightAt(0.0F, 0.0F, 0.03F) / reach) * 57.3F;
        const float ran = (reach - Radius) / Radius;
        std::printf("  %2.0f degrees: %zu grains run out %.2f radii, slope %.1f degrees, %.3f m/s left, %.1f ms a step\n", static_cast<double>(angle), rest.all.size(), static_cast<double>(ran),
                    static_cast<double>(slope), static_cast<double>(rest.fastest()), rest.milliseconds / 40.0);
        check(rest.fastest() < 0.01F, "a heap comes to rest");
        check(reach < before && slope < angle, "the more friction, the shorter the way, and nowhere steeper than it holds");
        check(angle != 30.0F || (ran > 0.6F && ran < 1.6F), "it runs out about as far as in experiments");
        before = reach;
    }
}

// A block higher than wide: dry it falls apart, wet and of snow it stands.
void testStand(Studio& studio) {
    float top[3];
    float reach[3];
    for (int kind = 0; kind < 3; ++kind) {
        Heap heap({1.6F, 0.6F, 1.6F}, 0.01F, kind == 2 ? GrainMaterial::Snow : GrainMaterial::Sand);
        heap.change({{G::Cohesion, kind == 1 ? 2000.0F : 0.0F}});
        heap.pour(LiquidShape::Box, {0.0F, 0.2F, 0.0F}, {0.3F, 0.4F, 0.3F});
        const Grains rest = after(studio, heap, 30);
        top[kind] = rest.heightAt(0.0F, 0.0F, 0.05F);
        reach[kind] = rest.share(0.98, [](const ParticleRecord& p) { return std::max(std::abs(p.x), std::abs(p.z)); });
    }
    std::printf("  a block of 0.4 m: dry %.3f, wet %.3f, snow %.3f m high afterwards\n", static_cast<double>(top[0]), static_cast<double>(top[1]), static_cast<double>(top[2]));
    check(top[0] < 0.24F && reach[0] > 0.25F, "dry sand falls apart");
    check(top[1] > 0.37F && reach[1] < 0.17F && top[2] > 0.37F && reach[2] < 0.17F, "wet sand and snow stand");
}

// Snow under a ball stays packed; a bridge of it carries itself, and breaks when one falls on it.
void testSnow(Studio& studio) {
    Heap field({1.0F, 1.0F, 1.0F}, 0.0125F, GrainMaterial::Snow);
    field.pour(LiquidShape::Box, {0.0F, 0.15F, 0.0F}, {1.0F, 0.3F, 1.0F});
    field.body(true, {0.0F, 0.6F, 0.0F}, 0.25F, 1500.0F);
    const Grains dented = after(studio, field, 30);
    const float under = dented.bodies->motions[0].centre.y - 0.125F;
    const auto densityIn = [&](float x, float z) { // of what it was, between the floor and the ball
        const auto count = std::count_if(dented.all.begin(), dented.all.end(), [&](const ParticleRecord& p) { return std::abs(p.x - x) < 0.05F && std::abs(p.z - z) < 0.05F && p.y < 0.1F; });
        return static_cast<double>(count) / (0.1 * 0.1 * 0.1) * std::pow(0.0125, 3.0);
    };
    const double packed = densityIn(0.0F, 0.0F);
    const double loose = densityIn(0.375F, 0.375F);
    std::printf("  a ball lies %.3f m deep in 0.3 m of snow, %.3f m/s left: %.2f of the density under it, %.2f beside\n", static_cast<double>(0.3F - under),
                static_cast<double>(length(dented.bodies->motions[0].velocity)), packed, loose);
    check(under < 0.27F && under > 0.05F && length(dented.bodies->motions[0].velocity) < 0.05F, "snow gives way and then bears it");
    check(packed > 1.15 * loose && std::abs(loose - 1.0) < 0.1, "it stays packed");

    float middle[2];
    for (const bool hit : {false, true}) {
        Heap bridge({1.6F, 1.2F, 0.5F}, 0.0125F, GrainMaterial::Snow);
        bridge.change({{G::Stretch, 0.03F}});
        bridge.pour(LiquidShape::Box, {-0.35F, 0.2F, 0.0F}, {0.3F, 0.4F, 0.3F});
        bridge.pour(LiquidShape::Box, {0.35F, 0.2F, 0.0F}, {0.3F, 0.4F, 0.3F});
        bridge.pour(LiquidShape::Box, {0.0F, 0.46F, 0.0F}, {1.0F, 0.12F, 0.3F});
        bridge.body(true, {0.0F, hit ? 0.8F : 1.1F, hit ? 0.0F : 5.0F}, 0.2F, 2500.0F);
        const Grains now = after(studio, bridge, 16);
        middle[hit] = now.heightAt(0.0F, 0.0F, 0.05F);
    }
    std::printf("  a bridge of snow: %.3f m high in the middle, %.3f once a ball fell on it\n", static_cast<double>(middle[0]), static_cast<double>(middle[1]));
    check(middle[0] > 0.45F && middle[1] < 0.35F, "a bridge of snow carries itself and breaks under a ball");
}

// Balls that fall 0.2 m into sand. Uehara et al. 2003: 0.14 / tan(angle) sqrt(density) D^(2/3) H^(1/3), cgs.
void testBodies(Studio& studio) {
    float before = 0.0F;
    for (const float density : {300.0F, 2500.0F, 8000.0F}) {
        Heap heap({1.0F, 1.0F, 1.0F}, 0.0125F);
        heap.pour(LiquidShape::Box, {0.0F, 0.15F, 0.0F}, {1.0F, 0.3F, 1.0F});
        heap.body(true, {0.0F, 0.6F, 0.0F}, 0.2F, density);
        const float settled = after(studio, heap, 15).bodies->motions[0].centre.y;
        const RigidMotion ball = after(studio, heap, 40).bodies->motions[0];
        const float deep = 0.3F - (ball.centre.y - 0.1F);
        const float measured = 0.0014F / std::tan(35.0F * 0.01745F) * std::sqrt(density / 1600.0F) * std::pow(20.0F, 2.0F / 3.0F) * std::cbrt(20.0F + deep * 100.0F);
        std::printf("  a ball of %4.0f kg/m3 goes %.3f m deep (experiments %.3f), then %.3f m more\n", static_cast<double>(density), static_cast<double>(deep), static_cast<double>(measured),
                    static_cast<double>(settled - ball.centre.y));
        check(deep > before + 0.02F && deep < 0.29F, "the heavier, the deeper, not to the floor");
        check(deep > 0.5F * measured && deep < 3.5F * measured, "about as deep as measured: a body feels the sand a step late");
        check(std::abs(settled - ball.centre.y) < 0.015F && length(ball.velocity) < 0.03F, "then it lies still");
        before = deep;
    }

    // Far from the middle of the world a crate lies as level: it turns round the centre of its mass.
    {
        Heap heap({2.4F, 0.8F, 0.6F}, 0.0125F);
        heap.pour(LiquidShape::Box, {0.0F, 0.1F, 0.0F}, {2.4F, 0.2F, 0.6F});
        heap.body(false, {0.8F, 0.32F, 0.0F}, 0.2F, 600.0F);
        const RigidMotion crate = after(studio, heap, 40).bodies->motions[0];
        const Vec3 up = transformPoint(crate.place(), {0.8F, 1.32F, 0.0F}) - transformPoint(crate.place(), {0.8F, 0.32F, 0.0F});
        const float tilt = std::acos(std::min(up.y, 1.0F)) * 57.2958F;
        std::printf("  a crate 0.8 m beside the middle lies in the sand %.1f degrees off level\n", static_cast<double>(tilt));
        check(tilt < 6.0F && std::abs(crate.centre.x - 0.8F) < 0.03F, "it is not turned over by where it is");
    }

    // An avalanche takes a crate along, and no faster than itself.
    Heap heap({2.4F, 0.8F, 0.6F}, 0.0125F);
    heap.change({{G::Friction, 25.0F}});
    const int slide = heap.pour(LiquidShape::Box, {-0.8F, 0.3F, 0.0F}, {0.8F, 0.6F, 0.6F});
    set(heap.stack, slide, LiquidSourceValues::Velocity, 2.0F);
    heap.body(false, {0.1F, 0.105F, 0.0F}, 0.2F, 200.0F);
    float fastest = 0.0F;
    for (int step = 2; step <= 26; step += 3) {
        fastest = std::max(fastest, after(studio, heap, step).bodies->motions[0].velocity.x);
    }
    const RigidMotion crate = after(studio, heap, 40).bodies->motions[0];
    std::printf("  an avalanche of 2 m/s takes a crate %.2f m along, up to %.2f m/s\n", static_cast<double>(crate.centre.x - 0.1F), static_cast<double>(fastest));
    check(crate.centre.x > 0.3F && fastest < 2.6F && length(crate.velocity) < 0.05F, "sand carries a crate, does not throw it, and lets it lie");

    set(heap.stack, heap.solver, G::Push, 0.0F);
    check(!isTwoWay(*simulationAt(heap.stack, heap.subnet, contextAt(3))->now), "without a push nothing is measured");
    check(std::abs(after(studio, heap, 14).bodies->motions[0].centre.x - 0.1F) < 0.01F, "and the crate stays");
}

// The same bits again, from a step kept on the way and with too little room at first; what
// is poured fills up to Most Particles; an obstacle keeps it off; a draft is a coarser heap.
void testSame(Studio& studio, const std::shared_ptr<VulkanContext>& context) {
    Heap heap({1.0F, 1.0F, 1.0F}, 0.02F);
    const int jet = heap.pour(LiquidShape::Nozzle, {0.0F, 0.8F, 0.0F}, {0.2F, 0.1F, 0.2F});
    set(heap.stack, jet, LiquidSourceValues::Mode, 1.0F);
    set(heap.stack, jet, LiquidSourceValues::Velocity + 1, -1.5F);
    heap.change({{G::Most, 20000.0F}});
    const int shield = addNode(heap.stack, "scene3d.mesh");
    set(heap.stack, shield, SceneValues::MeshSource, 3.0F);
    set(heap.stack, shield, 1, 0.3F);
    for (int axis = 0; axis < 3; ++axis) {
        set(heap.stack, shield, SceneValues::ScaleX + axis, 0.3F);
    }
    const int obstacle = addNode(heap.stack, "simulation.liquidCollision", heap.subnet);
    require(heap.stack.connect(shield, heap.subnet) && heap.stack.connect(heap.input, obstacle, EffectPorts::Second) && heap.stack.connect(obstacle, heap.above), "an obstacle");
    const Grains some = after(studio, heap, 8);
    const Grains straight = after(studio, heap, 30);
    const Grains full = after(studio, heap, 60);
    const auto poured = 3.14159 * 0.01 * 1.5 * 8.0 / 25.0 / 8e-6; // at least: gravity takes it away faster
    std::printf("  poured: %zu grains after 8 steps (at least %.0f), %zu, %zu at the end\n", some.all.size(), poured, straight.all.size(), full.all.size());
    check(static_cast<double>(some.all.size()) > 0.9 * poured && static_cast<double>(some.all.size()) < 2.2 * poured, "as much is poured as flows out");
    check(full.all.size() == 20000, "no more than Most Particles");
    int within = 0;
    for (const ParticleRecord& p : straight.all) {
        within += std::sqrt(p.x * p.x + (p.y - 0.3F) * (p.y - 0.3F) + p.z * p.z) < 0.15F - 0.04F ? 1 : 0; // a voxel
    }
    check(within == 0, QStringLiteral("it flows round an obstacle: %1 within").arg(within));

    // New ones line up as the GPU gets to them: the same grains, whatever their order.
    const auto same = [](const Grains& a, const Grains& b) {
        std::vector<ParticleRecord> sorted[2] = {a.all, b.all};
        for (std::vector<ParticleRecord>& all : sorted) {
            std::sort(all.begin(), all.end(), [](const ParticleRecord& p, const ParticleRecord& q) { return std::tie(p.x, p.y, p.z) < std::tie(q.x, q.y, q.z); });
        }
        return a.all.size() == b.all.size() && std::memcmp(sorted[0].data(), sorted[1].data(), a.all.size() * sizeof(ParticleRecord)) == 0;
    };
    check(same(straight, after(studio, heap, 30)), "going back gives the same bits");
    Studio fresh(context);
    check(same(straight, after(fresh, heap, 30)), "so does starting over");

    // Grains flung apart need more blocks than a heap.
    Heap wide({6.0F, 3.0F, 6.0F}, 0.01F);
    wide.change({{G::Gravity + 1, 0.0F}});
    for (int i = 0; i < 12; ++i) {
        const float turn = static_cast<float>(i) * 0.5236F;
        const int part = wide.pour(LiquidShape::Box, {2.0F * std::cos(turn), 1.5F, 2.0F * std::sin(turn)}, {1.0F, 1.6F, 0.03F});
        set(wide.stack, part, LiquidSourceValues::Rotation + 1, -static_cast<float>(i) * 30.0F);
    }
    const Grains spread = after(studio, wide, 2);
    std::printf("  %zu grains in thin sheets, %.0f ms with starting over\n", spread.all.size(), spread.milliseconds);
    check(spread.fastest() < 1e-3F && spread.all.size() > 500000, "with too little room at first none is lost");

    std::size_t node = 0;
    set(heap.stack, heap.subnet, SubnetValues::PreviewVoxels, 1.0F);
    const auto coarse = heap.stack.simulationOf(heap.subnet, contextAt(8, true), &node);
    SimulationFrame frame;
    RigidFrameHandle none;
    QString error;
    require(coarse && studio.frames->simulate(*coarse, node, {}, &frame, &none, &error), error);
    const auto alive = [&] { const auto all = frame.records(); return std::count_if(all.begin(), all.end(), [](const ParticleRecord& p) { return p.alive(); }); }();
    std::printf("  half the voxels: %lld grains of %zu\n", static_cast<long long>(alive), some.all.size());
    check(alive > 0 && static_cast<std::size_t>(alive) * 5 < some.all.size(), "a draft of half the voxels has an eighth of the grains");
}

void testShared() {
    Heap heap({1.0F, 1.0F, 1.0F}, 0.0125F);
    heap.pour(LiquidShape::Box, {0.0F, 0.3F, 0.0F}, {0.6F, 0.6F, 0.6F});
    std::size_t node = 0;
    const auto recipe = heap.stack.simulationOf(heap.subnet, contextAt(4), &node);
    require(recipe != nullptr, "there is a simulation");
    simlab::Lab lab;
    lab.checkShared("sand", recipe->nodes[node].simulation->timeline->at(1), 6, 256ULL << 20);
}

// What it costs, and that it is seen.
void testMany(Studio& studio) {
    Heap heap({2.0F, 1.0F, 2.0F}, 0.01F);
    heap.change({{G::Most, 2000000.0F}});
    heap.pour(LiquidShape::Box, {0.0F, 0.35F, 0.0F}, {1.3F, 0.7F, 1.3F});
    const Grains first = after(studio, heap, 2);
    const Grains more = after(studio, heap, 12);
    std::printf("  %zu grains: %.0f ms a step\n", more.all.size(), more.milliseconds / 10.0);
    check(first.all.size() > 1100000 && more.milliseconds / 10.0 < 1000.0, "a million grains take less than a second a step");
    const int light = fxtest::add(heap.stack, "scene3d.light", {{"intensity", 3.0F}, {"rotateX", -40.0F}, {"rotateY", 40.0F}});
    const int camera = fxtest::add(heap.stack, "scene3d.camera", {{"translateY", 1.6F}, {"translateZ", 3.2F}, {"rotateX", -22.0F}});
    const int view = addNode(heap.stack, "scene3d.merge");
    const int both = addNode(heap.stack, "scene3d.merge");
    require(heap.stack.connect(outputOf(heap.subnet, SimulationOutput::Particles), both) && heap.stack.connect(light, both, EffectPorts::Second) && heap.stack.connect(both, view) &&
                heap.stack.connect(camera, view, EffectPorts::Second), "in the light");
    for (int engine = 0; engine < 2; ++engine) {
        const int render = fxtest::add(heap.stack, "scene3d.render", {{"engine", static_cast<float>(engine)}, {"pathSamples", 16.0F}});
        require(heap.stack.connect(view, render), "a picture of it");
        const QImage seen = studio.picture(heap.stack, render, contextAt(12));
        check(mostOf(seen, 3) > 0.9F && mostOf(seen, 0) > 0.1F, engine == 0 ? "they are seen" : "the path tracer sees them");
    }
}

} // namespace

void testGranular(const std::shared_ptr<VulkanContext>& context) {
    Studio studio(context);
    testFall(studio);
    testColumn(studio);
    testStand(studio);
    testSnow(studio);
    testBodies(studio);
    testSame(studio, context);
    testShared();
    testMany(studio);
}
