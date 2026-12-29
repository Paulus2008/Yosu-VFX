// Fields: what an expression means and what it says when it cannot be read, what a brush
// paints, that the GPU works out the same as the CPU, what fields do to particles, smoke,
// liquids, sand, bodies, ropes and cloth, and the brush in the 3D view.

#include "LiquidRows.h"
#include "SimulationStudio.h"

#include "App/Viewer/SceneViewport.h"
#include "backend/Scene3D/Graph/SceneEvaluator.h"
#include "backend/Scene3D/Graph/SceneHost.h"
#include "backend/Simulation/Fields/FieldProgram.h"
#include "backend/Simulation/Fields/FieldStrokes.h"
#include "backend/Simulation/Fields/FlowNoise.h"
#include "backend/Simulation/Fields/SimulationField.h"

#include <QApplication>
#include <QElapsedTimer>
#include <QTest>

#include <cmath>

using namespace simlab;
namespace studio = simstudio;

namespace {

Vec3 valueOf(const char* text, const FieldPlace& place = {}, const Vec3& abc = {}) {
    std::string error;
    const std::optional<FieldProgram> program = FieldProgram::compile(text, &error);
    require(program.has_value(), QStringLiteral("%1: %2").arg(QLatin1String(text), QString::fromStdString(error)));
    return program->at(place, abc);
}
bool near(const Vec3& a, const Vec3& b, float off = 1e-5F) { return length(a - b) <= off * std::max(1.0F, length(b)); }

// --- what is written ------------------------------------------------------------------------

void testExpressions() {
    const FieldPlace place{{1.0F, 2.0F, -3.0F}, {0.5F, 0.0F, 4.0F}, 0.25F, 2.0F, 3.0F, 1.5F};
    const std::pair<const char*, Vec3> cases[] = {
        {"1 + 2 * 3", {7, 7, 7}},
        {"(1 + 2) * 3", {9, 9, 9}},
        {"2 ^ 3 ^ 2", {512, 512, 512}},
        {"-2 ^ 2", {-4, -4, -4}},
        {"7 % 3 - 8 / 4 / 2", {0, 0, 0}},
        {"pos", {1, 2, -3}},
        {"pos.y + z", {-1, -1, -1}},
        {"vel * density", {0.125F, 0, 1}},
        {"vec(x, temperature, fuel) + time", {2.5F, 3.5F, 4.5F}},
        {"vec(a, b, c)", {10, 20, 30}},
        {"x < y ? 5 : 6", {5, 5, 5}},
        {"x > y || !(z >= 0) && y != 2 ? 5 : 6", {6, 6, 6}},
        {"dot(pos, vel)", {-11.5F, -11.5F, -11.5F}},
        {"cross(vec(1, 0, 0), vec(0, 1, 0))", {0, 0, 1}},
        {"length(vec(3, 4, 0))", {5, 5, 5}},
        {"normalize(vec(0, 0, 9))", {0, 0, 1}},
        {"length(z) + normalize(z) + dot(x, y)", {4, 4, 4}},
        {"clamp(pos, -1, 1)", {1, 1, -1}},
        {"mix(1, 3, 0.25)", {1.5F, 1.5F, 1.5F}},
        {"smoothstep(0, 2, 1)", {0.5F, 0.5F, 0.5F}},
        {"min(x, y) + max(x, y) + abs(z) + sign(z) + floor(2.7) + fract(2.75)", {7.75F, 7.75F, 7.75F}},
        {"sqrt(9) + exp(0) + log(1) + sin(pi / 2) + cos(0) + pow(2, 3)", {14, 14, 14}},
        {"r = length(pos.x); s = r * 2; s + r", {3, 3, 3}},
        {"1 / 0 + sqrt(-1) + normalize(vec(0, 0, 0))", {0, 0, 0}},
        {"1e30", {1e6F, 1e6F, 1e6F}},
        {"1.5e-1", {0.15F, 0.15F, 0.15F}},
    };
    for (const auto& [text, wanted] : cases) {
        const Vec3 made = valueOf(text, place, {10.0F, 20.0F, 30.0F});
        check(near(made, wanted), QStringLiteral("%1 is %2 %3 %4").arg(QLatin1String(text)).arg(static_cast<double>(made.x)).arg(static_cast<double>(made.y)).arg(static_cast<double>(made.z)));
    }
    check(near(valueOf("curl(pos * 2, time)", place), curlNoise(place.position * 2.0F, 1.5F)) && std::abs(valueOf("noise(pos, time)", place).x) <= 1.5F, "noise and its curl");
    check(FieldProgram::compile("pos.x")->isVector() == false && FieldProgram::compile("pos * 2")->isVector() && !FieldProgram::compile("length(pos)")->isVector() &&
              FieldProgram::compile("x > 0 ? pos : 0")->isVector(),
          "it is known what is a vector");

    std::string deep = "x";
    for (int i = 0; i < 40; ++i) deep = "x+(" + deep + ")";
    std::string wide = "x";
    for (int i = 0; i < 400; ++i) wide += "+x";
    for (const std::string& wrong : {std::string(), std::string("1 +"), std::string("(1"), std::string("foo"), std::string("vec(1, 2)"), std::string("sin()"), std::string("pos.w"), std::string("1 2"),
                                     std::string("= 3"), std::string("pos = 3; pos"), std::string("a ? 1"), std::string("$"), std::string("r = 1;"), deep, wide, std::string(100000, '(')}) {
        std::string error;
        check(!FieldProgram::compile(wrong, &error) && !error.empty(), QStringLiteral("%1 is refused, with a reason").arg(QString::fromStdString(wrong.substr(0, 30))));
    }
}

// --- what is painted -------------------------------------------------------------------------

Vec3 paintAt(const PaintedField& field, const Vec3& at) {
    return field.isEmpty() ? Vec3{} : PaintedField::at(field.values.data(), field.origin, field.cell, field.size.data(), field.parts == 3, at);
}

void testStrokes() {
    FieldStrokes strokes;
    strokes.strokes.push_back({0.5F, 2.0F, 0.0F, false, {{-1.0F, 0.0F, 0.0F}, {1.0F, 0.0F, 0.0F}}});
    strokes.strokes.push_back({0.25F, 1.0F, 0.5F, true, {{0.0F, 0.0F, 0.0F}}});
    const FieldStrokes again = FieldStrokes::parse(strokes.text());
    check(again.strokes.size() == 2 && again.text() == strokes.text() && again.strokes[1].erases && near(again.strokes[0].points[1], {1.0F, 0.0F, 0.0F}), "strokes come back from their text");
    check(FieldStrokes::parse("").strokes.empty() && FieldStrokes::parse("nonsense;1 2|;0.5 1 0.5 0|1 2 3").strokes.size() <= 1, "what cannot be read is left out");

    const Vec3 half{2.0F, 2.0F, 2.0F};
    const PaintedField amount = strokes.painted(half * -1.0F, half, 0.05F, false);
    check(near(paintAt(amount, {-0.8F, 0.1F, 0.0F}), {2.0F, 2.0F, 2.0F}) && near(paintAt(amount, {0.0F, 0.9F, 0.0F}), {}), "its strength within the tube, nothing outside");
    check(paintAt(amount, {0.0F, 0.0F, 0.0F}).x < 0.05F && near(paintAt(amount, {0.0F, 0.4F, 0.0F}), {2.0F, 2.0F, 2.0F}), "erased in the middle of the eraser alone");
    check(amount.values.size() < 64U * 32U * 32U, "it covers what is painted, not the box");
    const PaintedField wind = strokes.painted(half * -1.0F, half, 0.05F, true);
    check(wind.parts == 3 && near(paintAt(wind, {-0.8F, 0.1F, 0.0F}), {2.0F, 0.0F, 0.0F}), "a direction is that of the brush");
    FieldStrokes twice = strokes;
    twice.strokes[0].points = {{-1.0F, 0.0F, 0.0F}, {1.0F, 0.0F, 0.0F}, {-1.0F, 0.0F, 0.0F}, {1.0F, 0.0F, 0.0F}};
    check(near(paintAt(twice.painted(half * -1.0F, half, 0.05F, false), {-0.8F, 0.1F, 0.0F}), {2.0F, 2.0F, 2.0F}), "a stroke over itself does not add up");
    check(strokes.painted({5.0F, 5.0F, 5.0F}, {6.0F, 6.0F, 6.0F}, 0.05F, false).isEmpty(), "outside of the box nothing is kept");
    strokes.strokes[0].radius = 1000.0F;
    check(static_cast<std::int64_t>(strokes.painted(half * -1000.0F, half * 1000.0F, 0.01F, false).values.size()) <= FieldStrokes::MostSamples, "never more samples than there may be");
}

// --- the GPU and the CPU ----------------------------------------------------------------------

SimulationRow expression(const char* text, Vec3 abc = {}) {
    SimulationRow row = rowOf(SimulationOp::FieldExpression, FieldExpressionValues::Count);
    set(row, FieldExpressionValues::A, {abc.x, abc.y, abc.z});
    row.text = text;
    return row;
}
SimulationRow painting(bool vectors, const char* strokes, float size = 4.0F) {
    SimulationRow row = rowOf(SimulationOp::PaintField, PaintFieldValues::Count);
    set(row, PaintFieldValues::Paints, {vectors ? 1.0F : 0.0F, 0.0F, 0.0F, 0.0F, size, size, size, 1.0F});
    row.text = strokes;
    return row;
}
SimulationRow fieldForce(float strength, Vec3 direction, float response, int kinds) {
    SimulationRow row = force(ForceKind::Gravity, strength, {direction.x, direction.y, direction.z}, response);
    row.values[ForceValues::Kind] = static_cast<float>(kinds);
    return row;
}
// Dust in a ball that flies apart, and a force with a field.
SimulationMoment dust(const SimulationRow& force, const SimulationRow& field) {
    SimulationMoment moment;
    SimulationRow born = emitter(48000.0F, 100000.0F, 1.5F);
    set(born, EmitterValues::Shape, {static_cast<float>(EmitterShape::Sphere), 0.0F, 0.0F, 0.0F, 0.0F, 0.0F, 0.0F, 2.0F, 2.0F, 2.0F});
    born.values[EmitterValues::Spread] = 180.0F;
    moment.rows = {born, force, field};
    moment.rows[1].field = 2;
    moment.systems.push_back({0, {1}, {}});
    return moment;
}

void testSame(Lab& lab) {
    const char* const programs[] = {
        "vec(noise(pos * 3), noise(pos, time), y % 0.3) * 4",
        "curl(pos * 1.5, time * 0.4) * a",
        "r = length(vec(x, 0, z)); cross(vec(0, 1, 0), normalize(pos)) * exp(-r * r) * b + smoothstep(0, 1, r) * vec(sin(x * 3), cos(y * 2), tan(z * 0.5))",
        "x < 0 && y > 0 || !(z != z) && z > 0.4 ? pos * dot(pos, vel) : min(abs(vel), 2) - max(floor(pos * 4), fract(pos * 4))",
        "mix(vel, vec(atan2(z, x), sqrt(abs(y)), log(abs(x) + 1)), clamp(time, 0, 0.7)) + sign(pos) * pow(abs(x), 1.5) + step(0.2, y) - c ^ 2 / (density + 3)",
    };
    constexpr float Dt = 1.0F / 24.0F;
    for (const char* text : programs) {
        const SimulationRow field = expression(text, {2.0F, -3.0F, 0.5F});
        const SimulationMoment moment = dust(fieldForce(1.0F, {0.0F, 1.0F, 0.0F}, 0.0F, 7), field);
        const std::optional<SimulationField> here = SimulationField::of(field);
        require(here.has_value(), QLatin1String(text));
        SimulationState before;
        SimulationState after;
        lab.run([&](int) { return moment; }, 3, &before);
        lab.run([&](int) { return moment; }, 4, &after);
        const std::vector<Particle> then = lab.particles(before);
        const std::vector<Particle> now = lab.particles(after);
        require(then.size() > 4000 && now.size() > then.size(), "there is dust");
        // Its values jump; where a point sits on a jump rounding decides.
        std::vector<float> off;
        float most = 0.0F;
        for (std::size_t i = 0; i < then.size(); ++i) {
            const Particle& p = then[i];
            float best = 1e30F;
            for (const float seconds : {3.0F * Dt, 4.0F * Dt}) {
                const Vec3 wanted = here->at({{p.x, p.y, p.z}, {p.vx, p.vy, p.vz}, 0.0F, 0.0F, 0.0F, seconds});
                const Vec3 got = Vec3{now[i].vx - p.vx, now[i].vy - p.vy, now[i].vz - p.vz} * (1.0F / Dt);
                best = std::min(best, length(got - wanted) / std::max(1.0F, length(wanted)));
                most = std::max(most, length(wanted));
            }
            off.push_back(best);
        }
        std::sort(off.begin(), off.end());
        const float nearly = off[off.size() * 995 / 1000];
        std::printf("  %zu places, up to %.1f: 99.5 %% within %.1e  %.40s\n", off.size(), static_cast<double>(most), static_cast<double>(nearly), text);
        check(nearly < 2e-3F && most > 0.1F, QStringLiteral("the GPU says the same as the CPU: %1").arg(QLatin1String(text)));
        lab.drop(before);
        lab.drop(after);
    }
}

// --- particles ----------------------------------------------------------------------------------

void testParticles(Lab& lab) {
    // One particle at rest and an acceleration of 3 m/s^2, along Direction where it is no vector.
    const auto single = [&](const SimulationRow& force, const SimulationRow& field, int frames) {
        const auto at = [&](int frame) {
            SimulationMoment moment;
            moment.rows = {emitter(frame <= 1 ? 24.0F : 0.0F, 10.0F, 0.0F), force, field};
            moment.rows[1].field = field.values.empty() ? -1 : 2;
            moment.systems.push_back({0, {1}, {}});
            return moment;
        };
        SimulationState state;
        lab.run(at, frames, &state, 2);
        const std::vector<Particle> all = lab.particles(state);
        lab.drop(state);
        require(!all.empty(), "a particle");
        return Vec3{all[0].vx, all[0].vy, all[0].vz};
    };
    const Vec3 along = single(fieldForce(1.5F, {1.0F, 0.0F, 0.0F}, 0.0F, 7), expression("a", {2.0F, 0.0F, 0.0F}), 24);
    check(std::abs(along.x - 3.0F) < 0.15F && std::abs(along.y) < 1e-4F, QStringLiteral("a number accelerates along Direction: %1").arg(static_cast<double>(along.x)));
    const Vec3 taken = single(fieldForce(1.0F, {1.0F, 0.0F, 0.0F}, 8.0F, 7), expression("vec(0, 0, 2)"), 48);
    check(std::abs(taken.z - 2.0F) < 0.02F && std::abs(taken.x) < 1e-4F, "with a Response it is a speed that takes them along");
    const Vec3 painted = single(fieldForce(1.0F, {1.0F, 0.0F, 0.0F}, 8.0F, 7), painting(true, "3 2 0 0|0 -1 0,0 1 0"), 24);
    check(std::abs(painted.y - 2.0F) < 0.1F, QStringLiteral("so does a painted one: %1").arg(static_cast<double>(painted.y)));
    check(length(single(fieldForce(1.0F, {1.0F, 0.0F, 0.0F}, 0.0F, 7), SimulationRow(), 10)) < 1e-6F && length(single(fieldForce(1.0F, {1.0F, 0.0F, 0.0F}, 0.0F, 7), expression("1 +"), 10)) < 1e-6F,
          "no field, or one that cannot be read, does nothing");

    // What the smoke of a volume is where they are.
    SimulationMoment smoky;
    smoky.rows = {solver(0, 2.0F), source(1.0F, 0.5F, 8.0F, 0.0F), emitter(24000.0F, 50000.0F, 0.0F), fieldForce(1.0F, {0.0F, 0.0F, 1.0F}, 0.0F, 7), expression("density")};
    smoky.rows[0].values[SolverValues::Buoyancy] = 0.0F;
    set(smoky.rows[2], EmitterValues::Shape, {static_cast<float>(EmitterShape::Box), 0.0F, 1.0F, 0.0F, 0.0F, 0.0F, 0.0F, 1.8F, 0.1F, 0.1F});
    smoky.rows[3].field = 4;
    smoky.volumes.push_back({0, {1}});
    smoky.systems.push_back({2, {3}, {}, -1, -1, {0}});
    SimulationState state;
    lab.run([&](int) { return smoky; }, 12, &state);
    float within = 0.0F;
    float outside = 0.0F;
    for (const Particle& p : lab.particles(state)) {
        (std::abs(p.x) < 0.15F ? within : outside) = std::max(std::abs(p.x) < 0.15F || std::abs(p.x) > 0.7F ? p.vz : 0.0F, std::abs(p.x) < 0.15F ? within : outside);
    }
    lab.drop(state);
    check(within > 0.05F && outside < 0.02F * within, QStringLiteral("the density of a volume: %1 within it, %2 outside").arg(static_cast<double>(within)).arg(static_cast<double>(outside)));
}

// --- smoke, liquids ---------------------------------------------------------------------------------

void testFlows(Lab& lab) {
    { // a box of smoke, as much as the field says
        const auto filled = [&](const SimulationRow& field) {
            SimulationMoment moment;
            moment.rows = {solver(0, 2.0F), source(1.0F, 1.6F, 24.0F, 0.0F), field};
            moment.rows[0].values[SolverValues::Buoyancy] = 0.0F;
            moment.rows[1].values[SourceValues::Shape] = 3.0F;
            moment.rows[1].field = 2;
            moment.volumes.push_back({0, {1}});
            SimulationState state;
            lab.run([&](int) { return moment; }, 1, &state);
            const SimulationGrid grid = state.volumes[0].grid;
            const std::vector<float> cells = lab.scalars(state);
            lab.drop(state);
            return [grid, cells](Vec3 at) {
                const Vec3 p = (at - grid.origin) * (1.0F / grid.voxel);
                const std::size_t cell = static_cast<std::size_t>(p.x) + static_cast<std::size_t>(grid.size[0]) * (static_cast<std::size_t>(p.y) + static_cast<std::size_t>(grid.size[1]) * static_cast<std::size_t>(p.z));
                return cells[cell * 4];
            };
        };
        const auto ramp = filled(expression("x > 0 ? 1 : 0.25"));
        check(ramp({0.4F, 1.0F, 0.0F}) > 0.5F && std::abs(ramp({-0.4F, 1.0F, 0.0F}) / ramp({0.4F, 1.0F, 0.0F}) - 0.25F) < 0.02F && ramp({0.95F, 1.0F, 0.0F}) < 1e-3F, "a source gives as much as its field, within its box");
        const auto brush = filled(painting(false, "0.3 1 0.2 0|-0.4 1 0,0.4 1 0"));
        check(brush({0.0F, 1.0F, 0.0F}) > 0.5F && brush({0.0F, 1.6F, 0.0F}) < 1e-3F && brush({0.0F, 1.0F, 0.5F}) < 1e-3F, "smoke lies where it was painted");
    }
    { // two jets against each other are no push that is the same everywhere
        SimulationMoment moment;
        moment.rows = {solver(0, 2.0F), source(1.0F, 1.2F, 4.0F, 0.0F), fieldForce(1.0F, {}, 20.0F, 6), expression("vec(-z, 0, x) * 3")};
        moment.rows[0].values[SolverValues::Buoyancy] = 0.0F;
        moment.rows[2].op = SimulationOp::VolumeForce;
        moment.rows[2].field = 3;
        moment.volumes.push_back({0, {1}, {}, {2}});
        SimulationState state;
        lab.run([&](int) { return moment; }, 12, &state);
        const SimulationGrid grid = state.volumes[0].grid;
        const std::vector<float> flow = lab.velocity(state);
        lab.drop(state);
        const auto x = static_cast<std::size_t>((0.3F - grid.origin.x) / grid.voxel);
        const auto y = static_cast<std::size_t>((1.0F - grid.origin.y) / grid.voxel);
        const auto z = static_cast<std::size_t>(-grid.origin.z / grid.voxel);
        const float turning = flow[(x + static_cast<std::size_t>(grid.size[0]) * (y + static_cast<std::size_t>(grid.size[1]) * z)) * 4 + 2];
        check(std::abs(turning - 0.9F) < 0.2F, QStringLiteral("a VolumeForce turns the air: %1 m/s (0.9)").arg(static_cast<double>(turning)));
    }
    { // a drop without weight
        std::vector<SimulationRow> rows{liquidSolver({2.0F, 2.0F, 2.0F}, 0.04F), liquidSource(LiquidShape::Sphere, {0.0F, 1.0F, 0.0F}, {0.6F, 0.6F, 0.6F}), fieldForce(1.0F, {1.0F, 0.0F, 0.0F}, 0.0F, 6)};
        rows[0].values[LiquidSolverValues::Gravity + 1] = 0.0F;
        rows[2].op = SimulationOp::LiquidForce;
        SimulationMoment moment = liquidOf(rows);
        moment.rows.push_back(expression("density * 2"));
        moment.rows[2].field = 3;
        SimulationState state;
        lab.run([&](int) { return moment; }, 10, &state, 2);
        const Lab::Liquid drop = lab.liquid(state);
        lab.drop(state);
        double speed = 0.0;
        for (const Vec3& v : drop.velocities) speed += static_cast<double>(v.x) / static_cast<double>(drop.velocities.size());
        check(!drop.velocities.empty() && std::abs(speed - 20.0 / 24.0) < 0.1, QStringLiteral("a liquid is pushed: %1 m/s (0.83)").arg(speed));
    }
}

// --- from the nodes on ----------------------------------------------------------------------------------

struct Graph {
    EffectStack stack;
    int subnet = 0;
    int output = 0;
    Graph() {
        subnet = studio::addNode(stack, "simulation.subnet");
        output = studio::inside(stack, subnet, "simulation.output");
        stack.remove(stack.indexOfNode(studio::inside(stack, subnet, "simulation.particleEmitter")));
    }
    int node(const char* id, std::initializer_list<std::pair<int, float>> values = {}) {
        const int made = studio::addNode(stack, id, subnet);
        for (const auto& [index, value] : values) studio::set(stack, made, index, value);
        return made;
    }
    void wire(int from, int to, int port = EffectPorts::Main) { require(stack.connect(from, to, port), "a wire"); }
    int expression(const char* text) {
        const int made = node("simulation.fieldExpression");
        stack.setText(stack.indexOfNode(made), QLatin1String(text));
        return made;
    }
    int cube(Vec3 at, Vec3 size, float source = 1.0F, float turn = 0.0F) {
        return node("scene3d.mesh", {{SceneValues::MeshSource, source}, {0, at.x}, {1, at.y}, {2, at.z}, {SceneValues::RotateX, turn}, {SceneValues::ScaleX, size.x}, {SceneValues::ScaleX + 1, size.y}, {SceneValues::ScaleX + 2, size.z}});
    }
    std::uint64_t identity() const { return studio::simulationAt(stack, subnet, studio::contextAt(0))->identity; }
    SimulationFrame after(studio::Studio& in, int step, RigidFrameHandle* bodies) const {
        std::size_t node = 0;
        const auto recipe = stack.simulationOf(subnet, studio::contextAt(step), &node);
        require(recipe != nullptr, "there is a simulation");
        SimulationFrame frame;
        RigidFrameHandle none;
        QString error;
        require(in.frames->simulate(*recipe, node, {}, &frame, bodies ? bodies : &none, &error), error);
        return frame;
    }
};

void testGraph() {
    Graph graph;
    const int emitter = graph.node("simulation.particleEmitter");
    const int force = graph.node("simulation.particleForce", {{ForceValues::Kind, 7.0F}});
    const int paint = graph.node("simulation.paintField");
    graph.wire(emitter, force);
    graph.wire(force, graph.output);
    const std::uint64_t alone = graph.identity();
    graph.wire(paint, force, EffectPorts::Second);
    const std::uint64_t empty = graph.identity();
    check(alone != empty, "a field belongs to the simulation");
    for (const int value : {PaintFieldValues::Radius, PaintFieldValues::Strength, PaintFieldValues::Softness, PaintFieldValues::Erase}) {
        studio::set(graph.stack, paint, value, 0.8F);
    }
    check(graph.identity() == empty, "the brush in the hand does not");
    graph.stack.setText(graph.stack.indexOfNode(paint), QStringLiteral("0.5 1 0.5 0|0 1 0"));
    const std::uint64_t painted = graph.identity();
    check(painted != empty, "a stroke does");
    const auto recipe = studio::simulationAt(graph.stack, graph.subnet, studio::contextAt(0));
    const SimulationMoment& now = *recipe->now;
    require(now.systems.size() == 1 && now.systems[0].forces.size() == 1, "a force");
    check(SimulationField::wiredTo(now, now.systems[0].forces[0]).has_value(), "it is wired to the force");
    EffectStack loaded = EffectStack::fromJson(graph.stack.toJson());
    check(studio::simulationAt(loaded, graph.subnet, studio::contextAt(0))->identity == painted, "strokes are saved with the project");
    check(!graph.stack.canConnect(emitter, force, EffectPorts::Second) && !graph.stack.canConnect(paint, graph.output), "fields go into ports for fields only");

    const int words = graph.expression("curl(pos, time)");
    graph.wire(words, force, EffectPorts::Second);
    const std::uint64_t first = graph.identity();
    graph.stack.setText(graph.stack.indexOfNode(words), QStringLiteral("curl(pos, time) * 2"));
    check(graph.identity() != first, "another expression is another simulation");
}

void testNodes(studio::Studio& in) {
    { // bodies without weight: half the field pushes one, the other half not
        Graph graph;
        const int left = graph.node("simulation.rigidObject", {{RigidObjectValues::LinearDamping, 0.0F}});
        const int right = graph.node("simulation.rigidObject", {{RigidObjectValues::LinearDamping, 0.0F}});
        const int push = graph.node("simulation.rigidForce", {{ForceValues::Kind, 7.0F}, {ForceValues::Strength, 1.0F}, {ForceValues::Response, 0.0F}});
        const int solver = graph.node("simulation.rigidSolver", {{RigidSolverValues::Ground, 0.0F}, {RigidSolverValues::Gravity + 1, 0.0F}});
        graph.wire(graph.cube({-1.0F, 0.0F, 0.0F}, {0.5F, 0.5F, 0.5F}), left, EffectPorts::Second);
        graph.wire(graph.cube({1.0F, 0.0F, 0.0F}, {0.5F, 0.5F, 0.5F}), right, EffectPorts::Second);
        graph.wire(left, right);
        graph.wire(right, push);
        graph.wire(graph.expression("x > 0 ? vec(0, 0, 2) : vec(0, 0, 0)"), push, EffectPorts::Second);
        graph.wire(push, solver);
        graph.wire(solver, graph.output, EffectPorts::Mask);
        RigidFrameHandle bodies;
        graph.after(in, 25, &bodies);
        require(bodies && bodies->motions.size() == 2, "two bodies");
        check(std::abs(bodies->motions[0].velocity.z) < 1e-4F && std::abs(bodies->motions[1].velocity.z - 2.0F) < 0.12F,
              QStringLiteral("a field pushes bodies where it is: %1 and %2 m/s").arg(static_cast<double>(bodies->motions[0].velocity.z)).arg(static_cast<double>(bodies->motions[1].velocity.z)));
    }
    { // a cut and glued block that falls: glue painted away does not hold
        const auto piecesOf = [&](const char* strength) {
            Graph graph;
            const int block = graph.node("simulation.rigidObject");
            const int cut = graph.node("simulation.voronoiFracture", {{FractureValues::Pieces, 40.0F}});
            const int glue = graph.node("simulation.rigidConstraint", {{RigidConstraintValues::BreakImpulse, 1.0e6F}});
            const int solver = graph.node("simulation.rigidSolver");
            graph.wire(graph.cube({0.0F, 2.0F, 0.0F}, {1.0F, 1.0F, 1.0F}), block, EffectPorts::Second);
            graph.wire(block, cut);
            graph.wire(cut, glue);
            graph.wire(graph.expression(strength), glue, EffectPorts::Second);
            graph.wire(glue, solver);
            graph.wire(solver, graph.output, EffectPorts::Mask);
            RigidFrameHandle bodies;
            graph.after(in, 5, &bodies);
            return bodies->motions.size();
        };
        const std::size_t whole = piecesOf("1");
        const std::size_t half = piecesOf("x > 0 ? 1 : 0");
        const std::size_t loose = piecesOf("0");
        std::printf("  glue: %zu body whole, %zu with one half loose, %zu without\n", whole, half, loose);
        check(whole == 1 && loose > 30 && half > 5 && half < loose, "glue is as strong as its field says, place by place");
    }
    { // a rope under a load, strong but for one place
        const auto lowest = [&](const char* strength) {
            Graph graph;
            const int rope = graph.node("simulation.deformable", {{DeformableValues::Kind, static_cast<float>(DeformableKind::Rope)}, {DeformableValues::Tear, 400.0F}, {DeformableValues::Line, 1.0F},
                                                                 {DeformableValues::From, 0.0F}, {DeformableValues::From + 1, 2.0F}, {DeformableValues::From + 2, 0.0F},
                                                                 {DeformableValues::To, 0.0F}, {DeformableValues::To + 1, 1.0F}, {DeformableValues::To + 2, 0.0F}});
            const int pin = graph.node("simulation.deformablePin", {{DeformablePinValues::Place, static_cast<float>(DeformablePinPlace::Start)}});
            const int solver = graph.node("simulation.deformerSolver", {{DeformerSolverValues::Ground, 0.0F}});
            graph.wire(graph.expression(strength), rope, EffectPorts::Mask);
            graph.wire(rope, pin);
            graph.wire(pin, solver);
            graph.wire(solver, graph.output, EffectPorts::Deformables);
            const std::vector<float> floats = graph.after(in, 25, nullptr).deformer;
            const std::size_t points = (floats.size() / 8 + 1) / 2;
            float low = 1e9F;
            for (std::size_t i = 0; i < points; ++i) low = std::min(low, floats[i * 4 + 1]);
            return low;
        };
        check(lowest("1") > 0.8F && lowest("abs(y - 1.5) < 0.06 ? 0.001 : 1") < 0.0F, "a rope tears where its field makes it weak");
    }
    { // a flag of which one half is in the wind
        Graph graph;
        const int cloth = graph.node("simulation.deformable", {{DeformableValues::Kind, static_cast<float>(DeformableKind::Cloth)}, {DeformableValues::Sheet, 0.5F}});
        const int solver = graph.node("simulation.deformerSolver", {{DeformerSolverValues::Ground, 0.0F}, {DeformerSolverValues::Gravity + 1, 0.0F}, {DeformerSolverValues::Gusts, 0.0F}});
        graph.wire(graph.cube({}, {0.5F, 1.0F, 0.5F}, 2.0F, 90.0F), cloth, EffectPorts::Second);
        graph.wire(cloth, solver);
        graph.wire(graph.expression("vec(0, 0, 10)"), solver, EffectPorts::Motion);
        graph.wire(solver, graph.output, EffectPorts::Deformables);
        const std::vector<float> floats = graph.after(in, 10, nullptr).deformer;
        const std::size_t points = floats.size() / 8;
        require(points > 50, "cloth");
        const float speed = floats[(points + points / 2) * 4 + 2];
        const float wanted = 10.0F - 10.0F / (1.0F + 0.6F * 1.2F / 0.5F * 10.0F * 0.4F);
        check(std::abs(speed - wanted) < 0.1F * wanted, QStringLiteral("a field blows cloth along like wind: %1 m/s (%2)").arg(static_cast<double>(speed)).arg(static_cast<double>(wanted)));
    }
    { // sand without weight
        Graph graph;
        const int solver = graph.node("simulation.granularSolver", {{GranularSolverValues::Centre + 1, 1.0F}, {GranularSolverValues::Size, 2.0F}, {GranularSolverValues::Size + 1, 2.0F}, {GranularSolverValues::Size + 2, 2.0F},
                                                                   {GranularSolverValues::Separation, 0.03F}, {GranularSolverValues::Gravity + 1, 0.0F}});
        const int lump = graph.node("simulation.liquidSource", {{LiquidSourceValues::Shape, 0.0F}, {LiquidSourceValues::Position + 1, 1.0F}, {LiquidSourceValues::Size, 0.4F}, {LiquidSourceValues::Size + 1, 0.4F}, {LiquidSourceValues::Size + 2, 0.4F}});
        const int push = graph.node("simulation.liquidForce", {{ForceValues::Kind, 6.0F}, {ForceValues::Strength, 1.0F}, {ForceValues::Direction, 1.0F}, {ForceValues::Response, 0.0F}});
        graph.wire(lump, push);
        graph.wire(graph.expression("2 * density"), push, EffectPorts::Second);
        graph.wire(push, solver);
        graph.wire(solver, graph.output);
        std::vector<ParticleRecord> all = graph.after(in, 10, nullptr).records();
        all.erase(std::remove_if(all.begin(), all.end(), [](const ParticleRecord& p) { return !p.alive(); }), all.end());
        double speed = 0.0;
        for (const ParticleRecord& p : all) speed += static_cast<double>(p.vx) / static_cast<double>(all.size());
        check(all.size() > 500 && std::abs(speed - 0.8) < 0.1, QStringLiteral("sand is pushed: %1 m/s (0.8)").arg(speed));
    }
}

// --- the brush in the view ---------------------------------------------------------------------------------

void testBrush() {
    Graph graph;
    const int emitter = graph.node("simulation.particleEmitter");
    const int force = graph.node("simulation.particleForce", {{ForceValues::Kind, 7.0F}});
    const int paint = graph.node("simulation.paintField");
    graph.wire(emitter, force);
    graph.wire(paint, force, EffectPorts::Second);
    graph.wire(force, graph.output);

    auto host = std::make_shared<SceneHost>();
    host->evaluate = [assets = std::make_shared<SceneAssetCache>()](const SceneRecipe& recipe) { return evaluateRecipe(recipe, *assets, {}); };
    SceneHost::setShared(host);
    SceneViewport view;
    view.resize(480, 320);
    view.show();
    require(QTest::qWaitForWindowExposed(&view), "the view is there");
    view.setRecipe(meshRecipe([](std::vector<float>& values) { values[SceneValues::MeshSource] = 1.0F; }));
    require(QTest::qWaitFor([&] { return view.evaluation() != nullptr; }, 5000), "a scene");
    QTest::qWait(300);

    FieldBrush::Setup setup;
    setup.node = paint;
    setup.container = graph.subnet;
    setup.brush = {0.1F, 3.0F, 0.5F, false, {}};
    setup.size = {4.0F, 4.0F, 4.0F};
    int handed = 0;
    std::string text;
    view.setBrushHandler([&](int node, const std::string& strokes) {
        ++handed;
        text = strokes;
        FieldBrush::Setup next = setup;
        next.node = node;
        next.text = strokes;
        view.setBrush(next);
        return node == paint;
    });
    view.setBrush(setup);
    check(view.brush().isActive(), "the brush of the node is in the hand");
    const QPoint middle = view.rect().center();
    const Vec3 eye = view.gizmoView().eye;
    const auto drag = [&](QPoint from, QPoint to, Qt::KeyboardModifiers keys = Qt::NoModifier) {
        QTest::mousePress(&view, Qt::LeftButton, keys, from);
        for (int i = 1; i <= 8; ++i) {
            const QPointF at = QPointF(from) + QPointF(to - from) * (i / 8.0);
            QMouseEvent move(QEvent::MouseMove, at, view.mapToGlobal(at), Qt::NoButton, Qt::LeftButton, keys);
            QApplication::sendEvent(&view, &move);
        }
        QTest::mouseRelease(&view, Qt::LeftButton, keys, to);
    };
    drag(middle - QPoint(30, 0), middle + QPoint(30, 0));
    check(handed == 1, "one stroke is one edit");
    FieldStrokes made = FieldStrokes::parse(text);
    require(made.strokes.size() == 1 && made.strokes[0].points.size() > 2, "a stroke with points");
    check(made.strokes[0].strength == 3.0F && std::abs(made.strokes[0].radius - 0.1F) < 1e-6F, "with the brush of the node");
    float off = 0.0F;
    for (const Vec3& p : made.strokes[0].points) off = std::max(off, std::abs(std::max({std::abs(p.x), std::abs(p.y), std::abs(p.z)}) - 0.5F));
    check(off < 1e-3F, QStringLiteral("on the surface of the cube: %1 m off").arg(static_cast<double>(off)));
    check(near(view.gizmoView().eye, eye), "the camera stays where it is");
    drag({10, 60}, {40, 60});
    made = FieldStrokes::parse(text);
    check(handed == 2 && made.strokes.size() == 2, "and one in the air");
    QTest::keyClick(&view, Qt::Key_Backspace);
    check(handed == 3 && FieldStrokes::parse(text).strokes.size() == 1, "Backspace takes the last one back");
    drag(middle, middle + QPoint(60, 0), Qt::AltModifier);
    check(handed == 3 && !near(view.gizmoView().eye, eye, 1e-3F), "Alt turns the view");
    QTest::mousePress(&view, Qt::LeftButton, Qt::NoModifier, middle);
    QTest::keyClick(&view, Qt::Key_Escape);
    QTest::mouseRelease(&view, Qt::LeftButton, Qt::NoModifier, middle);
    check(handed == 3, "Esc drops the stroke being drawn");
    view.setBrush(std::nullopt);
    drag(middle, middle + QPoint(20, 0));
    check(handed == 3 && !view.brush().isActive(), "without the node nothing is painted");
}

// --- how long ---------------------------------------------------------------------------------------------------

void testSpeed(Lab& lab) {
    FieldStrokes strokes;
    for (int s = 0; s < 40; ++s) {
        FieldStroke stroke{0.15F, 1.0F, 0.5F, false, {}};
        for (int i = 0; i < 100; ++i) {
            const float t = static_cast<float>(i) * 0.06F;
            stroke.points.push_back({1.8F * std::sin(t + static_cast<float>(s)), -1.8F + 0.09F * static_cast<float>(s), 1.8F * std::cos(t * 1.3F)});
        }
        strokes.strokes.push_back(std::move(stroke));
    }
    QElapsedTimer clock;
    clock.start();
    const PaintedField field = strokes.painted({-2.0F, -2.0F, -2.0F}, {2.0F, 2.0F, 2.0F}, 4.0F / 128.0F, false);
    const double painted = static_cast<double>(clock.nsecsElapsed()) * 1e-6;
    std::printf("  40 strokes of 100 points, %zu samples: %.1f ms\n", field.values.size(), painted);
    check(painted < 1500.0, "strokes become a field quickly");

    SimulationMoment many = dust(fieldForce(1.0F, {0.0F, 1.0F, 0.0F}, 0.0F, 7), expression("curl(pos * 1.5, time * 0.4) + vec(0, density, 0) * sin(length(pos) * a)", {3.0F, 0.0F, 0.0F}));
    many.rows[0].values[EmitterValues::Rate] = 24.0e6F;
    many.rows[0].values[EmitterValues::Most] = 1.0e6F;
    const auto time = [&](const SimulationMoment& moment) {
        SimulationState state;
        double best = 1e30;
        lab.run([&](int) { return moment; }, 2, &state);
        for (int frame = 2; frame < 8; ++frame) best = std::min(best, lab.run([&](int) { return moment; }, frame + 1, &state, 1, frame));
        lab.drop(state);
        return best;
    };
    const double with = time(many);
    many.systems[0].forces.clear();
    std::printf("  1 000 000 particles: %.2f ms a step, %.2f without the field\n", with, time(many));
    check(with < 60.0, "an expression for a million particles is quick");
}

} // namespace

int main(int argc, char** argv) {
    QApplication application(argc, argv);
    testExpressions();
    testStrokes();
    testGraph();
    QString error;
    const std::shared_ptr<VulkanContext> context = VulkanContext::shared(&error);
    require(context != nullptr, error);
    {
        Lab lab;
        testSame(lab);
        testParticles(lab);
        testFlows(lab);
        testSpeed(lab);
    }
    {
        studio::Studio in(context);
        testNodes(in);
    }
    testBrush();
    return finish("simulation_field_tests");
}
