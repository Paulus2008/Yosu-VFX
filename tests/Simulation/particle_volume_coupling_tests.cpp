// Particles, volumes and geometry that act on each other, against what can be worked out
// by hand: children of particles (birth, trail, collision, death), curves over a life,
// particles in the flow of a volume, particles that feed one without gaps however fast
// they are, smoke round still and moving obstacles, OpenVDB files there and back, and the
// nodes for all of it from the graph to a frame.

#include "SimulationLab.h"

#include "App/Simulation/SimulationBaker.h"
#include "backend/Effects/Stack/EffectStack.h"
#include "backend/Effects/Stack/SimulationGraph.h"
#include "backend/RenderCore/Scene3D/SceneFrameSource.h"
#include "backend/Simulation/LifeCurves.h"
#include "backend/Simulation/VolumeFile.h"

#include <QDir>
#include <QFile>
#include <QGuiApplication>
#include <QTemporaryDir>

#include <algorithm>
#include <array>

#ifdef FX_WITH_OPENVDB
#ifndef NOMINMAX
#define NOMINMAX
#endif
#undef foreach
#undef emit
#include <openvdb/openvdb.h>
#include <openvdb/tools/LevelSetSphere.h>
#endif

using namespace simlab;

namespace {

bool near(double a, double b, double tolerance) { return std::abs(a - b) <= tolerance; }

SimulationRow spawn(SpawnTrigger trigger, float amount, float rate = 0.0F) {
    SimulationRow row = rowOf(SimulationOp::Spawn, SpawnValues::Count);
    row.values[SpawnValues::Trigger] = static_cast<float>(trigger);
    row.values[SpawnValues::Amount] = amount;
    row.values[SpawnValues::Rate] = rate;
    row.values[SpawnValues::Most] = 20000.0F;
    row.values[SpawnValues::Life] = 100.0F;
    row.values[SpawnValues::Group] = 1.0F;
    return row;
}
SimulationRow floorAt(float height, float bounce) {
    SimulationRow row = rowOf(SimulationOp::Collision, CollisionValues::Group + 1);
    row.values[CollisionValues::Source] = 1.0F;
    row.values[CollisionValues::Bounce] = bounce;
    row.values[CollisionValues::Floor] = height;
    return row;
}

// An emitter (row 0) and children of it (row 1).
struct Family {
    SimulationRow parents = emitter(480.0F, 1000.0F, 5.0F);
    SimulationRow children;
    std::vector<SimulationRow> forces; // of the parents
    std::vector<SimulationRow> colliders;
    bool single = false; // one parent, born in the first frame

    SimulationMoment at(int frame) const {
        SimulationMoment moment;
        moment.rows = {parents, children};
        if (single) {
            moment.rows[0].values[EmitterValues::Rate] = frame <= 1 ? 24.0F : 0.0F;
        }
        SimulationMoment::System system;
        system.emitter = 0;
        for (const SimulationRow& force : forces) {
            system.forces.push_back(static_cast<std::int32_t>(moment.rows.size()));
            moment.rows.push_back(force);
        }
        for (const SimulationRow& collider : colliders) {
            system.colliders.push_back(static_cast<std::int32_t>(moment.rows.size()));
            moment.rows.push_back(collider);
        }
        moment.systems.push_back(system);
        SimulationMoment::System born;
        born.emitter = 1;
        born.parent = 0;
        moment.systems.push_back(born);
        return moment;
    }
};
std::vector<Particle> aliveOf(Lab& lab, const SimulationState& state, std::size_t system) {
    const std::vector<Particle> all = lab.particles(state);
    const auto first = Lab::firstOf(state, system);
    const std::size_t last = std::min(all.size(), first + static_cast<std::size_t>(state.systems[system].used()));
    std::vector<Particle> alive;
    std::copy_if(all.begin() + static_cast<std::ptrdiff_t>(first), all.begin() + static_cast<std::ptrdiff_t>(last), std::back_inserter(alive),
                 [](const Particle& p) { return p.alive(); });
    return alive;
}
std::vector<Particle> childrenOf(Lab& lab, const Family& family, int frames, int substeps = 1) {
    SimulationState state;
    lab.run([&](int frame) { return family.at(frame); }, frames, &state, substeps);
    std::vector<Particle> children = aliveOf(lab, state, 1);
    lab.drop(state);
    return children;
}

void testSpawn(Lab& lab) {
    for (const int substeps : {1, 3}) {
        Family family;
        family.children = spawn(SpawnTrigger::Birth, 5.0F);
        const std::size_t born = childrenOf(lab, family, 24, substeps).size();
        check(born == 480 * 5, QStringLiteral("birth: five for each of 480 make %1 (%2 steps a frame)").arg(born).arg(substeps));
    }

    // A trail lies evenly behind its parent, across steps and frames.
    for (const int substeps : {1, 4}) {
        Family family;
        family.single = true;
        family.children = spawn(SpawnTrigger::Trail, 1.0F, 50.0F);
        std::vector<Particle> trail = childrenOf(lab, family, 48, substeps);
        std::sort(trail.begin(), trail.end(), [](const Particle& a, const Particle& b) { return a.y < b.y; });
        float least = 1e9F;
        float most = 0.0F;
        for (std::size_t i = 1; i < trail.size(); ++i) {
            least = std::min(least, trail[i].y - trail[i - 1].y);
            most = std::max(most, trail[i].y - trail[i - 1].y);
        }
        check(trail.size() >= 96 && trail.size() <= 100 && near(least, 0.1, 2e-3) && near(most, 0.1, 2e-3),
              QStringLiteral("trail: 50 a second at 5 m/s are %1, %2 to %3 m apart").arg(trail.size()).arg(least).arg(most));
    }

    Family falling;
    falling.single = true;
    falling.parents.values[EmitterValues::Speed] = 0.0F;
    falling.parents.values[EmitterValues::Position + 1] = 1.0F;
    falling.forces = {force(ForceKind::Gravity, 9.81F, {0.0F, -1.0F, 0.0F})};
    falling.colliders = {floorAt(0.0F, 0.5F)};
    falling.children = spawn(SpawnTrigger::Collision, 7.0F);
    falling.children.values[SpawnValues::Impact] = 3.0F; // the first one has 4.4 m/s, the second 2.2
    std::vector<Particle> splash = childrenOf(lab, falling, 30);
    bool onFloor = !splash.empty();
    for (const Particle& p : splash) {
        onFloor = onFloor && std::abs(p.y) < 0.01F;
    }
    check(splash.size() == 7 && onFloor, QStringLiteral("collision: seven where it hits, and only when it hits hard (%1)").arg(splash.size()));
    falling.children.values[SpawnValues::Impact] = 5.0F;
    check(childrenOf(lab, falling, 30).empty(), "too slow: none");

    Family dying;
    dying.parents.values[EmitterValues::Life] = 0.5F;
    dying.children = spawn(SpawnTrigger::Death, 3.0F);
    const std::vector<Particle> remains = childrenOf(lab, dying, 24);
    bool there = !remains.empty();
    for (const Particle& p : remains) {
        there = there && std::abs(p.y - 2.5F) < 0.01F; // 5 m/s for half a second
    }
    check(there && std::abs(static_cast<int>(remains.size()) - 240 * 3) <= 6, QStringLiteral("death: three where it ends, %1 of 240 dead").arg(remains.size()));

    // Their way: a share of the parent's, and their own within a cone round it.
    Family cone;
    cone.children = spawn(SpawnTrigger::Birth, 4.0F);
    cone.children.values[SpawnValues::Inherit] = 0.5F;
    for (const Particle& p : childrenOf(lab, cone, 12)) {
        require(near(p.vy, 2.5, 1e-3) && near(p.vx, 0.0, 1e-4), "Velocity Inheritance 0.5 of 5 m/s");
    }
    cone.children.values[SpawnValues::Inherit] = 0.0F;
    cone.children.values[SpawnValues::Speed] = 2.0F;
    cone.children.values[SpawnValues::SpeedVariation] = 0.25F;
    cone.children.values[SpawnValues::Spread] = 30.0F;
    float widest = 0.0F;
    float slowest = 1e9F;
    float fastest = 0.0F;
    double sideways = 0.0;
    const std::vector<Particle> fan = childrenOf(lab, cone, 12);
    for (const Particle& p : fan) {
        const float speed = std::sqrt(p.vx * p.vx + p.vy * p.vy + p.vz * p.vz);
        widest = std::max(widest, std::acos(std::clamp(p.vy / speed, -1.0F, 1.0F)) * 57.29578F);
        slowest = std::min(slowest, speed);
        fastest = std::max(fastest, speed);
        sideways += p.vx;
    }
    check(widest <= 30.05F && widest > 28.0F && near(sideways / static_cast<double>(fan.size()), 0.0, 0.08), QStringLiteral("cone: up to %1 of 30 degrees, evenly round").arg(widest));
    check(slowest >= 1.499F && slowest < 1.55F && fastest <= 2.501F && fastest > 2.45F, QStringLiteral("speed variance: %1 to %2 m/s").arg(slowest).arg(fastest));

    Family flood;
    flood.children = spawn(SpawnTrigger::Birth, 4096.0F);
    flood.children.values[SpawnValues::Most] = 100.0F;
    check(childrenOf(lab, flood, 12).size() == 100, "Max Particle Budget: never more, however many are wanted");

    // Children of children.
    Family family;
    family.children = spawn(SpawnTrigger::Birth, 2.0F);
    SimulationMoment three = family.at(5);
    three.rows.push_back(spawn(SpawnTrigger::Birth, 3.0F));
    SimulationMoment::System last;
    last.emitter = static_cast<std::int32_t>(three.rows.size()) - 1;
    last.parent = 1;
    three.systems.push_back(last);
    SimulationState state;
    lab.run([&](int) { return three; }, 25, &state);
    const std::size_t third = aliveOf(lab, state, 2).size();
    check(third >= 480 * 6 && third <= 500 * 6, QStringLiteral("children of children: %1").arg(third));
    const std::vector<Particle> once = lab.particles(state);
    SimulationState again;
    lab.run([&](int) { return three; }, 25, &again);
    const std::vector<Particle> twice = lab.particles(again);
    check(once.size() == twice.size() && std::memcmp(once.data(), twice.data(), once.size() * sizeof(Particle)) == 0, "the same bits twice");
    lab.drop(state);
    lab.drop(again);
}

void testCurves() {
    const LifeCurves curves = LifeCurves::parse("scale=0:0.2,0.3:1,1:0;drag=0.5:2;ramp=1:0.2:0:0,0:4:2:1;spin=0:-3,1:3");
    check(LifeCurves::parse(curves.text()).text() == curves.text() && curves.ramp.front().color[0] == 4.0F, "curves are kept as text, in order");
    check(near(curves.valueAt(LifeCurves::Scale, 0.3F), 1.0, 1e-6) && curves.valueAt(LifeCurves::Scale, -1.0F) == 0.2F && curves.valueAt(LifeCurves::Scale, 2.0F) == 0.0F,
          "through its keys, and still beyond them");
    bool within = true;
    float before = 0.2F;
    for (int i = 0; i <= 300; ++i) {
        const float value = curves.valueAt(LifeCurves::Scale, static_cast<float>(i) / 1000.0F);
        within = within && value >= before - 1e-6F && value <= 1.0F + 1e-6F;
        before = value;
    }
    check(within, "between two keys it never leaves them");
    check(curves.valueAt(LifeCurves::Opacity, 0.5F) == 1.0F && curves.isNeutral(LifeCurves::Opacity) && !curves.isNeutral(LifeCurves::Drag), "without keys it is 1");
    const std::array<float, 3> middle = curves.colorAt(0.5F);
    check(near(middle[0], 2.1, 1e-5) && near(middle[1], 1.0, 1e-5), "the ramp mixes, above 1 as well");
    for (const char* broken : {"", ";;;", "scale", "scale=", "scale=0", "scale=0:nan", "scale=0:1e99,x:1", "ramp=0:1:1", "other=0:1", "scale=0:1:2:3:4:5"}) {
        const LifeCurves none = LifeCurves::parse(broken);
        check(none.tracks[LifeCurves::Scale].empty() && none.ramp.empty(), QStringLiteral("nonsense is left out: \"%1\"").arg(QLatin1String(broken)));
    }
    LifeCurves full;
    for (int i = 0; i < 100; ++i) {
        full.setKey(LifeCurves::Scale, static_cast<float>(i) / 100.0F, 1000.0F);
    }
    check(full.tracks[LifeCurves::Scale].size() == LifeCurves::MostKeys && full.tracks[LifeCurves::Scale][0].value == LifeCurves::Highest, "keys and values have an end");
    const auto cool = LifeCurves::blackBody(1500.0F);
    const auto hot = LifeCurves::blackBody(6500.0F);
    check(cool[0] == 1.0F && cool[1] < 0.35F && cool[2] < 0.05F && hot[1] > 0.9F && hot[2] > 0.9F, "a black body cools from white to red");
}

void testAge(Lab& lab) {
    // Drag 2 / s times its curve: none in the first half of the life, all in the second.
    const auto speedAt = [&](const char* curve, int frames) {
        SimulationMoment moment;
        moment.rows = {emitter(24.0F, 1000.0F, 5.0F), rowOf(SimulationOp::Age, AgeValues::Count)};
        moment.rows[0].values[EmitterValues::Life] = 2.0F;
        moment.rows[1].values[AgeValues::Drag] = 2.0F;
        moment.rows[1].text = curve;
        SimulationMoment::System system;
        system.emitter = 0;
        system.age = 1;
        moment.systems.push_back(system);
        SimulationState state;
        lab.run([&](int) { return moment; }, frames, &state, 4);
        const std::vector<Particle> all = lab.particles(state);
        lab.drop(state);
        return std::pair(all.front().vy, all.front().age);
    };
    const auto [even, age] = speedAt("", 24);
    check(near(even, 5.0 * std::exp(-2.0 * age), 0.01), QStringLiteral("drag without a curve: %1 m/s at %2 s").arg(even).arg(age));
    const auto [early, early_] = speedAt("drag=0:0,0.499:0,0.501:1,1:1", 23);
    check(near(early, 5.0, 1e-3), QStringLiteral("none in the first half: %1").arg(early));
    const auto [late, lateAge] = speedAt("drag=0:0,0.499:0,0.501:1,1:1", 40);
    check(near(late, 5.0 * std::exp(-2.0 * (lateAge - 1.0)), 0.12), QStringLiteral("and all of it in the second: %1 at %2 s").arg(late).arg(lateAge));
}

float cellOf(const std::vector<float>& field, const SimulationGrid& g, int x, int y, int z, int part) {
    return field[(static_cast<std::size_t>(x) + static_cast<std::size_t>(g.size[0]) * (static_cast<std::size_t>(y) + static_cast<std::size_t>(g.size[1]) * static_cast<std::size_t>(z))) * 4 +
                 static_cast<std::size_t>(part)];
}
// Of the staggered field, by hand.
float flowOf(const std::vector<float>& field, const SimulationGrid& g, const Vec3& at, int part) {
    float c[3] = {(at.x - g.origin.x) / g.voxel - 0.5F, (at.y - g.origin.y) / g.voxel - 0.5F, (at.z - g.origin.z) / g.voxel - 0.5F};
    c[part] += 0.5F;
    float sum = 0.0F;
    for (int corner = 0; corner < 8; ++corner) {
        float weight = 1.0F;
        int cell[3];
        for (int axis = 0; axis < 3; ++axis) {
            const float low = std::floor(c[axis]);
            const float share = c[axis] - low;
            const bool upper = (corner >> axis & 1) != 0;
            cell[axis] = std::clamp(static_cast<int>(low) + (upper ? 1 : 0), 0, g.size[axis] - 1);
            weight *= upper ? share : 1.0F - share;
        }
        sum += weight * cellOf(field, g, cell[0], cell[1], cell[2], part);
    }
    return sum;
}

void testAdvect(Lab& lab) {
    SimulationMoment moment = volumeOf({solver(0, 2.0F), source(0.3F, 0.5F, 2.0F, 2.0F)});
    const auto system = static_cast<std::int32_t>(moment.rows.size());
    SimulationRow dust = emitter(2400.0F, 20000.0F, 0.0F);
    dust.values[EmitterValues::Shape] = static_cast<float>(EmitterShape::Box);
    set(dust, EmitterValues::Position, {0.0F, 0.8F, 0.0F});
    set(dust, EmitterValues::Size, {0.4F, 0.8F, 0.4F});
    moment.rows.push_back(dust);
    SimulationRow advect = rowOf(SimulationOp::Advect, AdvectValues::Group + 1);
    advect.values[AdvectValues::Weight] = 1.0F;
    advect.values[AdvectValues::Frequency] = 3.0F;
    moment.rows.push_back(advect);
    moment.systems.push_back({system, {system + 1}, {}, -1, -1, {0}});
    const auto difference = [&](const SimulationMoment& what, float* speed) {
        // A step takes them along with the flow it begins with.
        SimulationState state;
        lab.run([&](int) { return what; }, 29, &state);
        const std::vector<float> field = lab.velocity(state);
        lab.drop(state);
        lab.run([&](int) { return what; }, 30, &state);
        double off = 0.0;
        double all = 0.0;
        int count = 0;
        for (const Particle& p : lab.particles(state)) {
            if (!p.alive() || p.age < 0.1F) continue;
            // What it had on its way, not where that has led to.
            const Vec3 at{p.x - p.vx / 48.0F, p.y - p.vy / 48.0F, p.z - p.vz / 48.0F};
            const Vec3 d{p.vx - flowOf(field, state.volumes[0].grid, at, 0), p.vy - flowOf(field, state.volumes[0].grid, at, 1), p.vz - flowOf(field, state.volumes[0].grid, at, 2)};
            off += std::sqrt(d.x * d.x + d.y * d.y + d.z * d.z);
            all += std::sqrt(p.vx * p.vx + p.vy * p.vy + p.vz * p.vz);
            ++count;
        }
        lab.drop(state);
        require(count > 1000, "there is dust in the plume");
        *speed = static_cast<float>(all / count);
        return static_cast<float>(off / count);
    };
    float speed = 0.0F;
    const float off = difference(moment, &speed);
    check(speed > 0.3F && off < 0.1F * speed, QStringLiteral("Weight 1: as fast as the smoke round them, %1 m/s, off by %2").arg(speed).arg(off));
    SimulationMoment free = moment;
    free.rows.back().values[AdvectValues::Weight] = 0.0F;
    difference(free, &speed);
    check(speed < 1e-4F, "Weight 0: they do not notice it");
    SimulationMoment lazy = moment;
    lazy.rows.back().values[AdvectValues::Weight] = 0.1F;
    float slow = 0.0F;
    difference(lazy, &slow);
    difference(moment, &speed);
    check(slow > 0.2F * speed && slow < 0.95F * speed, QStringLiteral("Weight 0.1: they lag behind (%1 of %2 m/s)").arg(slow).arg(speed));
    SimulationMoment wild = moment;
    wild.rows.back().values[AdvectValues::Turbulence] = 0.5F;
    float fast = 0.0F;
    const float apart = difference(wild, &fast);
    check(apart > 3.0F * off && apart < fast, QStringLiteral("Turbulence Blend takes them off it: %1 m/s").arg(apart));
    // Outside of the grid nothing moves them; without a volume nothing breaks.
    SimulationMoment outside = moment;
    set(outside.rows[static_cast<std::size_t>(system)], EmitterValues::Position, {10.0F, 0.8F, 0.0F});
    SimulationState state;
    lab.run([&](int) { return outside; }, 12, &state);
    bool still = true;
    for (const Particle& p : lab.particles(state)) {
        still = still && p.vx == 0.0F && p.vy == 0.0F;
    }
    check(still, "outside of the grid there is no flow");
    lab.drop(state);
    SimulationMoment dry;
    dry.rows = {moment.rows[static_cast<std::size_t>(system)], advect};
    dry.systems.push_back({0, {1}, {}});
    lab.run([&](int) { return dry; }, 3, &state);
    check(lab.particles(state).size() == 300, "without a volume the node does nothing");
    lab.drop(state);
}

// One particle that crosses the grid, feeding it.
SimulationMoment bullet(int resolution, float speed, const Vec3& way, float share = 0.0F) {
    SimulationMoment moment;
    moment.rows = {solver(resolution, 2.0F), emitter(24.0F, 10.0F, speed), rowOf(SimulationOp::ParticleSource, ParticleSourceValues::Group + 1)};
    moment.rows[0].values[SolverValues::Buoyancy] = 0.0F;
    set(moment.rows[1], EmitterValues::Position, {-0.8F * way.x, 1.0F - 0.8F * way.y, -0.8F * way.z});
    set(moment.rows[1], EmitterValues::Direction, {way.x, way.y, way.z});
    moment.rows[2].values[ParticleSourceValues::Radius] = 0.06F;
    moment.rows[2].values[ParticleSourceValues::Density] = 24.0F;
    moment.rows[2].values[ParticleSourceValues::Temperature] = 1.5F;
    moment.rows[2].values[ParticleSourceValues::Velocity] = share;
    moment.systems.push_back({1, {}, {}});
    moment.volumes.push_back({0, {}, {{2, {0}}}});
    return moment;
}

void testFeeding(Lab& lab) {
    // All it gives off, whatever its speed and however many steps: born within the frame,
    // it feeds for what is left of it.
    const auto totalOf = [&](float speed, int substeps) {
        SimulationState state;
        lab.run([&](int) { return bullet(0, speed, {1, 0, 0}); }, 1, &state, substeps);
        const std::vector<Particle> particles = lab.particles(state);
        const std::vector<float> field = lab.scalars(state);
        double sum = 0.0;
        for (std::size_t i = 0; i < field.size(); i += 4) {
            sum += field[i];
        }
        lab.drop(state);
        return sum / static_cast<double>(particles.front().age);
    };
    const double slow = totalOf(0.5F, 1);
    const double fast = totalOf(30.0F, 1);
    const double split = totalOf(30.0F, 4);
    check(slow > 0.0 && near(fast / slow, 1.0, 0.03) && near(split / slow, 1.0, 0.03), QStringLiteral("as much smoke at any speed: %1 and %2 of it").arg(fast / slow).arg(split / slow));

    // Many cells a step and no beads: even smoke along the whole way.
    for (const auto& [resolution, way, substeps] : {std::tuple{0, Vec3{1, 0, 0}, 1}, {0, Vec3{0, 1, 0}, 3}, {4, Vec3{0, 0, 1}, 1}}) {
        SimulationState state;
        const auto at = [resolution = resolution, way = way](int frame) {
            SimulationMoment moment = bullet(resolution, 15.0F, way);
            moment.rows[1].values[EmitterValues::Rate] = frame <= 1 ? 24.0F : 0.0F;
            return moment;
        };
        lab.run(at, 2, &state, substeps);
        const Particle p = lab.particles(state).front();
        const std::vector<float> field = lab.scalars(state);
        const SimulationGrid g = state.volumes[0].grid;
        const Vec3 end{p.x, p.y, p.z};
        const float length = 15.0F * p.age;
        float least = 1e9F;
        float most = 0.0F;
        const int cells = static_cast<int>(length / g.voxel);
        const int rim = static_cast<int>(0.07F / g.voxel);
        for (int i = rim; i < cells - rim; ++i) {
            const Vec3 at = end - way * (static_cast<float>(i) * g.voxel);
            const float density = cellOf(field, g, static_cast<int>((at.x - g.origin.x) / g.voxel), static_cast<int>((at.y - g.origin.y) / g.voxel),
                                         static_cast<int>((at.z - g.origin.z) / g.voxel), 0);
            least = std::min(least, density);
            most = std::max(most, density);
        }
        check(cells > 30 && least > 0.0F && least > 0.9F * most, QStringLiteral("%1 cells of %2 in a frame without a gap: %3 to %4").arg(cells).arg(g.size[0]).arg(least).arg(most));
        lab.drop(state);
    }

    SimulationState state;
    lab.run([&](int) { return bullet(0, 10.0F, {1, 0, 0}, 1.0F); }, 1, &state);
    const Particle p = lab.particles(state).front();
    const std::vector<float> scalars = lab.scalars(state);
    const std::vector<float> velocity = lab.velocity(state);
    const SimulationGrid g = state.volumes[0].grid;
    const Vec3 half{p.x - 5.0F * p.age, p.y, p.z};
    const int cell[3] = {static_cast<int>((half.x - g.origin.x) / g.voxel), static_cast<int>((half.y - g.origin.y) / g.voxel), static_cast<int>((half.z - g.origin.z) / g.voxel)};
    float hottest = 0.0F;
    for (std::size_t i = 0; i < scalars.size(); i += 4) {
        hottest = std::max(hottest, scalars[i + 1]);
    }
    const float dragged = cellOf(velocity, g, cell[0], cell[1], cell[2], 0);
    check(hottest > 0.02F && hottest <= 1.5F, QStringLiteral("they heat it, never above what they are: %1").arg(hottest));
    check(dragged > 0.05F && dragged <= 10.0F, QStringLiteral("and take it along: %1 m/s").arg(dragged));
    lab.drop(state);

    // Beside the grid and through its corners.
    SimulationMoment beside = bullet(0, 200.0F, {0.577F, 0.577F, 0.577F}, 1.0F);
    beside.rows[1].values[EmitterValues::Rate] = 2400.0F;
    beside.rows[1].values[EmitterValues::Spread] = 180.0F;
    beside.rows[1].values[EmitterValues::Most] = 5000.0F;
    lab.run([&](int) { return beside; }, 6, &state);
    const std::vector<float> after = lab.scalars(state);
    check(std::all_of(after.begin(), after.end(), [](float v) { return std::isfinite(v) && v >= 0.0F; }), "faster than the grid is wide: nothing breaks");
    lab.drop(state);
}

SimulationRow ball(float x, float y, float radius, float friction = 0.0F, float push = 1.0F) {
    SimulationRow row = rowOf(SimulationOp::VolumeCollision, VolumeCollisionValues::Count);
    row.values[VolumeCollisionValues::Friction] = friction;
    row.values[VolumeCollisionValues::Push] = push;
    row.geometry = meshRecipe([=](std::vector<float>& v) {
        v[SceneValues::MeshSource] = 3.0F; // a sphere of 1 m
        v[SceneValues::TranslateX] = x;
        v[SceneValues::TranslateY] = y;
        v[SceneValues::UniformScale] = radius * 2.0F;
    });
    return row;
}
SimulationMoment with(SimulationMoment moment, const SimulationRow& obstacle) {
    moment.volumes[0].obstacles.push_back(static_cast<std::int32_t>(moment.rows.size()));
    moment.rows.push_back(obstacle);
    return moment;
}
// Greatest and mean divergence of the open cells, 1 / s.
std::pair<double, double> divergenceOf(const std::vector<float>& v, const SimulationGrid& g) {
    double most = 0.0;
    double sum = 0.0;
    std::size_t count = 0;
    for (int z = 1; z + 2 < g.size[2]; ++z) {
        for (int y = 1; y + 2 < g.size[1]; ++y) {
            for (int x = 1; x + 2 < g.size[0]; ++x) {
                if (cellOf(v, g, x, y, z, 3) > 0.5F) continue;
                const double d = (cellOf(v, g, x + 1, y, z, 0) - cellOf(v, g, x, y, z, 0) + cellOf(v, g, x, y + 1, z, 1) - cellOf(v, g, x, y, z, 1) +
                                  cellOf(v, g, x, y, z + 1, 2) - cellOf(v, g, x, y, z, 2)) / g.voxel;
                most = std::max(most, std::abs(d));
                sum += std::abs(d);
                ++count;
            }
        }
    }
    return {most, sum / static_cast<double>(count)};
}

void testObstacles(Lab& lab) {
    const SimulationMoment plume = volumeOf({solver(0, 2.0F), source(0.3F, 0.4F, 2.0F, 2.0F)});
    constexpr float Radius = 0.3F;
    constexpr float Height = 1.0F;
    const auto flowRound = [&](float friction, float edge, float vorticity, int frames = 36) {
        SimulationMoment moment = plume;
        moment.rows[0].values[SolverValues::Vorticity] = vorticity;
        SimulationRow obstacle = ball(0.0F, Height, Radius, friction);
        obstacle.values[VolumeCollisionValues::Edge] = edge;
        moment = with(moment, obstacle);
        SimulationState state;
        lab.run([&](int) { return moment; }, frames, &state);
        struct Result {
            std::vector<float> scalars, velocity;
            SimulationGrid grid;
        } result{lab.scalars(state), lab.velocity(state), state.volumes[0].grid};
        lab.drop(state);
        return result;
    };
    const auto slip = flowRound(0.0F, 0.0F, 0.0F);
    const SimulationGrid g = slip.grid;
    double inside = 0.0;
    double total = 0.0;
    double above = 0.0;
    double into = 0.0;
    double fastest = 0.0;
    double enstrophy = 0.0;
    const auto tangential = [&](const auto& flow) { // just outside of the surface, where the smoke comes from
        double sum = 0.0;
        int count = 0;
        for (int i = 0; i < 360; ++i) {
            const float a = static_cast<float>(i) * 0.0174533F;
            const float below = 0.9F; // radians from straight down
            const Vec3 normal{std::sin(below) * std::cos(a), -std::cos(below), std::sin(below) * std::sin(a)};
            const Vec3 at = Vec3{0.0F, Height, 0.0F} + normal * (Radius + 0.5F * g.voxel);
            const Vec3 v{flowOf(flow.velocity, g, at, 0), flowOf(flow.velocity, g, at, 1), flowOf(flow.velocity, g, at, 2)};
            const float along = v.x * normal.x + v.y * normal.y + v.z * normal.z;
            const Vec3 t = v - normal * along;
            sum += std::sqrt(t.x * t.x + t.y * t.y + t.z * t.z);
            into += &flow == &slip ? std::abs(along) : 0.0;
            ++count;
        }
        return sum / count;
    };
    const double sliding = tangential(slip);
    into /= 360.0;
    for (int z = 0; z < g.size[2]; ++z) {
        for (int y = 0; y < g.size[1]; ++y) {
            for (int x = 0; x < g.size[0]; ++x) {
                const Vec3 at = g.origin + Vec3{x + 0.5F, y + 0.5F, z + 0.5F} * g.voxel;
                const float r = std::sqrt(at.x * at.x + (at.y - Height) * (at.y - Height) + at.z * at.z);
                const float density = cellOf(slip.scalars, g, x, y, z, 0);
                total += density;
                inside += r < Radius - 1.5F * g.voxel ? density : 0.0F;
                above += at.y > Height + Radius ? density : 0.0F;
                fastest = std::max(fastest, static_cast<double>(std::abs(cellOf(slip.velocity, g, x, y, z, 1))));
            }
        }
    }
    check(inside < 1e-3 * total && above > 0.02 * total, QStringLiteral("smoke goes round a ball: %1 % in it, %2 % above it").arg(100.0 * inside / total).arg(100.0 * above / total));
    check(sliding > 0.1 && into < 0.25 * sliding, QStringLiteral("along its surface, not into it: %1 and %2 m/s").arg(sliding).arg(into));
    const auto [most, mean] = divergenceOf(slip.velocity, g);
    check(mean * g.voxel < 0.01 * fastest, QStringLiteral("free of divergence beside it: mean %1 1/s, most %2, at %3 m/s").arg(mean).arg(most).arg(fastest));

    const double sticking = tangential(flowRound(1.0F, 0.0F, 0.0F));
    check(sticking < 0.6 * sliding, QStringLiteral("no-slip holds it at the surface: %1 instead of %2 m/s").arg(sticking).arg(sliding));

    // Vorticity confinement: more small eddies in the free, and more still at the edge.
    const auto eddies = [&](const auto& flow, bool nearBall) {
        double sum = 0.0;
        for (int z = 2; z + 2 < g.size[2]; ++z) {
            for (int y = 2; y + 2 < g.size[1]; ++y) {
                for (int x = 2; x + 2 < g.size[0]; ++x) {
                    const Vec3 at = g.origin + Vec3{x + 0.5F, y + 0.5F, z + 0.5F} * g.voxel;
                    const float r = std::sqrt(at.x * at.x + (at.y - Height) * (at.y - Height) + at.z * at.z) - Radius;
                    if (r < (nearBall ? 1.8F : 3.0F) * g.voxel || (nearBall && r > 4.0F * g.voxel)) continue;
                    const double wz = cellOf(flow.velocity, g, x, y, z, 1) - cellOf(flow.velocity, g, x - 1, y, z, 1) - cellOf(flow.velocity, g, x, y, z, 0) + cellOf(flow.velocity, g, x, y - 1, z, 0);
                    sum += wz * wz;
                }
            }
        }
        return sum;
    };
    enstrophy = eddies(slip, false);
    const auto curled = flowRound(0.0F, 0.0F, 2.0F);
    // Before the flow breaks up: from then on the two are as different as any two.
    constexpr int Smooth = 28;
    const double atEdge = eddies(flowRound(0.0F, 4.0F, 2.0F, Smooth), true) / eddies(flowRound(0.0F, 0.0F, 2.0F, Smooth), true);
    const auto extreme = flowRound(0.0F, 100.0F, 100.0F); // all the inspector allows
    check(eddies(curled, false) > 1.1 * enstrophy, QStringLiteral("Vorticity Confinement keeps eddies alive: %1 times").arg(eddies(curled, false) / enstrophy));
    check(atEdge > 1.05, QStringLiteral("Edge Vorticity more of them at the ball: %1 times").arg(atEdge));
    float wildest = 0.0F;
    bool finite = true;
    for (std::size_t i = 0; i < extreme.velocity.size(); ++i) {
        finite = finite && std::isfinite(extreme.velocity[i]);
        wildest = std::max(wildest, i % 4 < 3 ? std::abs(extreme.velocity[i]) : 0.0F);
    }
    check(finite && wildest < 5.0 * fastest, QStringLiteral("at the ends of both sliders it stays stable: %1 instead of %2 m/s").arg(wildest).arg(fastest));

    // Air at rest, a ball moving through it at 1 m/s.
    const auto pushed = [&](float push) {
        SimulationMoment calm;
        calm.rows = {solver(0, 2.0F)};
        calm.volumes.push_back({0});
        SimulationState state;
        lab.run([&](int frame) { return with(calm, ball(-0.4F + static_cast<float>(frame) / 24.0F, 1.0F, 0.25F, 0.0F, push)); }, 12, &state);
        const std::vector<float> v = lab.velocity(state);
        const float before = flowOf(v, state.volumes[0].grid, {0.1F + 0.25F + 3.0F * state.volumes[0].grid.voxel, 1.0F, 0.0F}, 0);
        lab.drop(state);
        return before;
    };
    const float ahead = pushed(1.0F);
    check(ahead > 0.5F && ahead < 1.2F, QStringLiteral("a moving ball pushes the air before it: %1 of 1 m/s").arg(ahead));
    check(std::abs(pushed(0.0F)) < 0.05F, "with Push 0 it does not");
}

// Dissipation, cooling and lift each by itself.
void testDecay(Lab& lab) {
    const auto after = [&](int value, float to) {
        const auto at = [&](int frame) {
            SimulationMoment moment = volumeOf({solver(0, 2.0F), source(1.0F, 0.5F, 4.0F, 1.0F)});
            moment.rows[0].values[SolverValues::Buoyancy] = 0.0F;
            moment.rows[static_cast<std::size_t>(0)].values[static_cast<std::size_t>(value)] = to;
            if (frame > 4) {
                moment.volumes[0].sources.clear();
            }
            return moment;
        };
        std::array<double, 4> sums{};
        for (int part = 0; part < 2; ++part) {
            SimulationState state;
            lab.run(at, part == 0 ? 4 : 28, &state);
            const std::vector<float> field = lab.scalars(state);
            double height = 0.0;
            for (std::size_t i = 0; i < field.size(); i += 4) {
                sums[static_cast<std::size_t>(part) * 2] += field[i];
                sums[static_cast<std::size_t>(part) * 2 + 1] += field[i + 1];
                height += field[i] * static_cast<double>(i / 4 / static_cast<std::size_t>(state.volumes[0].grid.size[0]) % static_cast<std::size_t>(state.volumes[0].grid.size[1]));
            }
            lab.drop(state);
            if (part == 1) {
                return std::array<double, 3>{sums[2] / sums[0], sums[3] / sums[1], height / sums[2] / state.volumes[0].grid.size[1]};
            }
        }
        return std::array<double, 3>{};
    };
    const auto thinner = after(SolverValues::Dissipation, 1.0F);
    check(near(thinner[0], std::exp(-1.0), 0.02) && thinner[1] > 0.95, QStringLiteral("Smoke Dissipation 1/s: %1 is left after a second, the heat stays").arg(thinner[0]));
    const auto cooler = after(SolverValues::Cooling, 1.0F);
    check(cooler[0] > 0.95 && cooler[1] < 0.6, QStringLiteral("Cooling Rate: %1 of the heat is left, the smoke stays").arg(cooler[1]));
    const auto lifted = after(SolverValues::Buoyancy, 6.0F);
    const auto still = after(SolverValues::Buoyancy, 0.0F);
    check(lifted[2] > still[2] + 0.05 && near(still[2], 0.5, 0.02), QStringLiteral("Buoyancy Lift: the smoke rises from %1 to %2").arg(still[2]).arg(lifted[2]));
}

#ifdef FX_WITH_OPENVDB

SimulationRow volumeFile(const QString& path) {
    SimulationRow row = rowOf(SimulationOp::VolumeFile, VolumeFileValues::Count);
    set(row, VolumeFileValues::Scale, {1.0F});
    set(row, VolumeFileValues::Density, {1.0F, 1.0F, 1.0F, 1.0F});
    row.values[VolumeFileValues::Resolution] = 4.0F; // up to 384
    row.text = path.toStdString();
    return row;
}
std::uint16_t halfBits(float value) {
    const qfloat16 h(value);
    std::uint16_t bits = 0;
    std::memcpy(&bits, &h, 2);
    return bits;
}
float valueOf(const VolumeFrame& f, const std::vector<std::uint16_t>& numbers, const Vec3& world, int part) {
    const float c[3] = {(world.x - f.grid.origin.x) / f.grid.voxel, (world.y - f.grid.origin.y) / f.grid.voxel, (world.z - f.grid.origin.z) / f.grid.voxel};
    const int cell[3] = {static_cast<int>(std::floor(c[0])), static_cast<int>(std::floor(c[1])), static_cast<int>(std::floor(c[2]))};
    for (int axis = 0; axis < 3; ++axis) {
        if (cell[axis] < 0 || cell[axis] >= f.grid.size[axis]) return 0.0F;
    }
    const std::int32_t brick = cell[0] / 8 + f.grid.size[0] / 8 * (cell[1] / 8 + f.grid.size[1] / 8 * (cell[2] / 8));
    const auto found = std::lower_bound(f.bricks.begin(), f.bricks.end(), brick);
    if (found == f.bricks.end() || *found != brick) return 0.0F;
    const std::size_t at = static_cast<std::size_t>(found - f.bricks.begin()) * 512 + static_cast<std::size_t>(cell[0] % 8 + 8 * (cell[1] % 8) + 64 * (cell[2] % 8));
    qfloat16 h;
    std::memcpy(&h, &numbers[at * 4 + static_cast<std::size_t>(part)], 2);
    return static_cast<float>(h);
}

// A volume with a number of its own in every cell, in some of the bricks.
SimulationFrame scattered(int step) {
    SimulationFrame frame;
    frame.step = step;
    VolumeFrame& volume = frame.volumes.emplace_back();
    volume.grid.size[0] = 64;
    volume.grid.size[1] = 48;
    volume.grid.size[2] = 80;
    volume.grid.voxel = 0.03125F;
    volume.grid.origin = {-1.0F, 0.25F, -1.5F};
    std::uint32_t random = 11U + static_cast<std::uint32_t>(step);
    const auto next = [&random] {
        random = random * 1664525U + 1013904223U;
        return static_cast<float>(random >> 8U) / 16777216.0F;
    };
    for (std::int32_t brick = 0; brick < 8 * 6 * 10; ++brick) {
        // Always some in opposite corners: every frame has the same box.
        if (brick == 0 || brick == 8 * 6 * 10 - 1 || next() < 0.2F) {
            volume.bricks.push_back(brick);
        }
    }
    for (std::size_t i = 0; i < volume.bricks.size() * 512; ++i) {
        const bool some = next() < 0.7F || i == 0 || i == volume.bricks.size() * 512 - 1;
        volume.scalars.insert(volume.scalars.end(), {halfBits(some ? 0.01F + next() * 5.0F : 0.0F), halfBits(some ? next() : 0.0F), halfBits(0.0F), halfBits(some ? next() * 2.0F : 0.0F)});
        volume.velocity.insert(volume.velocity.end(), {halfBits(next() * 4.0F - 2.0F), halfBits(next() * 4.0F - 2.0F), halfBits(next() * 4.0F - 2.0F), 0});
    }
    return frame;
}

void testVolumeFiles() {
    QTemporaryDir directory;
    require(QDir(directory.path()).mkpath(QStringLiteral("Rauch ✓ größe")), "a folder with such a name");
    const auto path = [&](int number) { return directory.filePath(QStringLiteral("Rauch ✓ größe/wolke.%1.vdb").arg(number, 4, 10, QLatin1Char('0'))); };
    QString error;
    const SimulationFrame source = scattered(0);
    QElapsedTimer clock;
    clock.start();
    require(writeVolumeFile(path(7), source, nullptr, &error), error);
    require(writeVolumeFile(path(8), scattered(1), nullptr, &error) && writeVolumeFile(path(10), scattered(3), nullptr, &error), error);

    // By the library itself, as another program would.
    {
        QFile raw(path(7));
        require(raw.open(QIODevice::ReadOnly), "the file is there");
        const QString plain = directory.filePath(QStringLiteral("plain.vdb"));
        require(QFile::copy(path(7), plain), "copied to a plain name");
        openvdb::initialize();
        openvdb::io::File file(plain.toStdString());
        file.open();
        const auto density = openvdb::gridPtrCast<openvdb::FloatGrid>(file.readGrid("density"));
        const auto temperature = openvdb::gridPtrCast<openvdb::FloatGrid>(file.readGrid("temperature"));
        const auto flames = openvdb::gridPtrCast<openvdb::FloatGrid>(file.readGrid("flames"));
        const auto velocity = openvdb::gridPtrCast<openvdb::Vec3SGrid>(file.readGrid("vel"));
        require(density && temperature && flames && velocity, "density, temperature, flames and vel");
        file.close();
        std::size_t cells = 0;
        for (std::size_t i = 0; i < source.volumes[0].scalars.size(); i += 4) {
            cells += source.volumes[0].scalars[i] != 0 ? 1 : 0;
        }
        check(density->activeVoxelCount() == cells && density->tree().leafCount() <= source.volumes[0].bricks.size(), QStringLiteral("sparse: %1 of %2 cells").arg(density->activeVoxelCount()).arg(source.volumes[0].grid.voxels()));
        check(density->getGridClass() == openvdb::GRID_FOG_VOLUME && velocity->getGridClass() == openvdb::GRID_STAGGERED && near(density->voxelSize()[0], 0.03125, 1e-9), "a fog volume with its cell size, vel on the faces");
        const openvdb::Vec3d middle = density->indexToWorld(openvdb::Vec3d(0.0));
        check(near(middle.x(), -1.0 + 0.015625, 1e-6) && near(middle.y(), 0.25 + 0.015625, 1e-6), "where it was, by the middle of a cell");
    }

    // There and back.
    VolumeFiles files;
    const SimulationRow row = volumeFile(path(7));
    const SimulationGrid grid = files.grid(row, 1, &error);
    check(!grid.isEmpty() && near(grid.voxel, source.volumes[0].grid.voxel, 1e-7) && grid.size[0] % 8 == 0, "its own cell size " + error);
    const auto compare = [&](std::int32_t step, const SimulationFrame& all) {
        const VolumeFrame& wanted = all.volumes[0];
        const auto read = files.frame(row, 1, step, &error);
        require(read != nullptr, error);
        std::size_t wrong = 0;
        double faces = 0.0;
        for (std::size_t b = 0; b < wanted.bricks.size(); ++b) {
            const std::int32_t brick = wanted.bricks[b];
            for (int cell = 0; cell < 512; cell += 3) {
                const Vec3 at{static_cast<float>(brick % 8 * 8 + cell % 8) + 0.5F, static_cast<float>(brick / 8 % 6 * 8 + cell / 8 % 8) + 0.5F, static_cast<float>(brick / 48 * 8 + cell / 64) + 0.5F};
                const Vec3 world = wanted.grid.origin + at * wanted.grid.voxel;
                for (const int part : {0, 1, 3}) {
                    wrong += valueOf(*read, read->scalars, world, part) != valueOf(wanted, wanted.scalars, world, part) ? 1 : 0;
                }
                for (int part = 0; part < 3; ++part) {
                    faces = std::max(faces, static_cast<double>(std::abs(valueOf(*read, read->velocity, world, part) - valueOf(wanted, wanted.velocity, world, part))));
                }
            }
        }
        check(wrong == 0, QStringLiteral("step %1: %2 cells came back as others").arg(step).arg(wrong));
        check(faces < 2e-3, QStringLiteral("step %1: velocities off by %2").arg(step).arg(faces));
        check(read->grid == grid, "all frames on one grid");
    };
    compare(0, source);
    // A scene with many of them asks for all at every step: each is read once.
    std::vector<std::shared_ptr<const VolumeFrame>> sky;
    for (int round = 0; round < 2; ++round) {
        for (int cloud = 0; cloud < 12; ++cloud) {
            SimulationRow other = row;
            other.values[VolumeFileValues::Position] = static_cast<float>(cloud);
            const auto read = files.frame(other, 1, 0, &error);
            require(read != nullptr, error);
            if (round == 0) {
                sky.push_back(read);
            } else {
                check(read == sky[static_cast<std::size_t>(cloud)], QStringLiteral("volume %1 of 12 is not read again").arg(cloud));
            }
        }
    }
    check(files.identity(row, 1, 1) == files.identity(row, 1, 2) && files.identity(row, 1, 0) != files.identity(row, 1, 1), "a held file is the same one, the next is another");
    SimulationRow denser = row;
    denser.values[VolumeFileValues::Density] += 1.0F;
    check(files.identity(denser, 1, 0) != files.identity(row, 1, 0), "another Density is another volume");
    compare(1, scattered(1));
    compare(2, scattered(1)); // number 9 is missing: 8 holds
    compare(3, scattered(3));
    compare(50, scattered(3)); // and the last one from its end on
    std::printf("  four .vdb files out and in: %.0f ms\n", static_cast<double>(clock.elapsed()));

    // Out of a bake, numbered from its first frame on.
    SimulationStore store(directory.filePath(QStringLiteral("bakes")));
    require(store.begin(9, &error), error);
    for (int step = 0; step < 3; ++step) {
        require(store.write(9, scattered(step), &error), error);
    }
    require(store.finish({9, 2, QStringLiteral("me")}, &error), error);
    const QString out = directory.filePath(QStringLiteral("shot 1.v2.vdb"));
    std::atomic<bool> cancel{false};
    int told = 0;
    const SimulationBaker::Surfaces without; // no liquid, nobody asks
    error = SimulationBaker::exportBake(store, store.find(9), without, out, {98}, cancel, [&](int done, int total) { told += total == 3 && done == told + 1 ? 1 : 0; });
    check(error.isEmpty() && told == 3 && SimulationBaker::fileOf(out, 98) == directory.filePath(QStringLiteral("shot 1.v2.0098.vdb")), "a bake as files " + error);
    const SimulationRow exported = volumeFile(SimulationBaker::fileOf(out, 98));
    const auto third = VolumeFiles().frame(exported, 1, 2, &error);
    require(third != nullptr, error);
    const SimulationFrame meant = scattered(2);
    const Vec3 corner = meant.volumes[0].grid.origin + Vec3{0.5F, 0.5F, 0.5F} * meant.volumes[0].grid.voxel;
    check(valueOf(*third, third->scalars, corner, 0) == valueOf(meant.volumes[0], meant.volumes[0].scalars, corner, 0) && valueOf(meant.volumes[0], meant.volumes[0].scalars, corner, 0) > 0.0F, "each frame in its file");
    cancel = true;
    check(SimulationBaker::exportBake(store, store.find(9), without, directory.filePath(QStringLiteral("never.vdb")), {}, cancel, [](int, int) {}).isEmpty() &&
              !QFile::exists(directory.filePath(QStringLiteral("never.0000.vdb"))), "cancelled: nothing is written");
    cancel = false;
    SimulationFrame dry;
    require(store.begin(10, &error) && store.write(10, dry, &error) && store.finish({10, 0, QStringLiteral("me")}, &error), error);
    check(!SimulationBaker::exportBake(store, store.find(10), without, out, {}, cancel, [](int, int) {}).isEmpty(), "particles alone are no volume, and it says so");

    // Factors, scale and place.
    SimulationRow changed = row;
    set(changed, VolumeFileValues::Scale, {2.0F, 10.0F, 0.0F, 0.0F, 3.0F});
    const auto larger = VolumeFiles().frame(changed, 1, 0, &error);
    require(larger != nullptr, error);
    const Vec3 here = source.volumes[0].grid.origin + Vec3{0.5F, 0.5F, 0.5F} * source.volumes[0].grid.voxel;
    check(near(larger->grid.voxel, 0.0625, 1e-6) && near(valueOf(*larger, larger->scalars, here * 2.0F + Vec3{10.0F, 0.0F, 0.0F}, 0), 3.0 * valueOf(source.volumes[0], source.volumes[0].scalars, here, 0), 0.01),
          "Metres per Unit, Position and Density");
    // Coarser when there is no room, with as much smoke in it.
    SimulationRow fine = row;
    const auto draft = VolumeFiles().frame(fine, 16, 0, &error);
    require(draft != nullptr, error);
    const auto mass = [](const VolumeFrame& f) {
        double sum = 0.0;
        for (std::size_t i = 0; i < f.scalars.size(); i += 4) {
            qfloat16 h;
            std::memcpy(&h, &f.scalars[i], 2);
            sum += static_cast<double>(static_cast<float>(h));
        }
        return sum * std::pow(static_cast<double>(f.grid.voxel), 3.0);
    };
    check(draft->grid.voxel > source.volumes[0].grid.voxel * 2.0F && near(mass(*draft) / mass(source.volumes[0]), 1.0, 0.06), QStringLiteral("a draft in %1 cells holds %2 of the smoke").arg(draft->grid.size[2]).arg(mass(*draft) / mass(source.volumes[0])));

    // Of others: doubles, other names, no velocity, a level set, tiles.
    const QString foreign = directory.filePath(QStringLiteral("foreign.vdb"));
    {
        const auto smoke = openvdb::DoubleGrid::create(0.0);
        smoke->setName("Smoke");
        smoke->setTransform(openvdb::math::Transform::createLinearTransform(0.1));
        smoke->tree().fill(openvdb::CoordBBox(openvdb::Coord(-16), openvdb::Coord(15)), 0.75, true);
        openvdb::io::File file(foreign.toStdString());
        file.write({smoke});
    }
    const auto other = VolumeFiles().frame(volumeFile(foreign), 1, 0, &error);
    require(other != nullptr, error);
    check(near(valueOf(*other, other->scalars, {0.03F, 0.03F, 0.03F}, 0), 0.75, 1e-3) && valueOf(*other, other->scalars, {1.68F, 0.0F, 0.0F}, 0) == 0.0F, "a DoubleGrid \"Smoke\" made of tiles");

    // What is none.
    const auto refused = [&](const QString& name, const QByteArray& content) {
        QFile file(directory.filePath(name));
        require(file.open(QIODevice::WriteOnly) && file.write(content) == content.size(), name);
        file.close();
        error.clear();
        const auto none = VolumeFiles().frame(volumeFile(file.fileName()), 1, 0, &error);
        check(!none && !error.isEmpty(), QStringLiteral("%1 is refused: %2").arg(name, error));
    };
    refused(QStringLiteral("empty.vdb"), {});
    refused(QStringLiteral("text.vdb"), QByteArray(5000, 'x'));
    QFile whole(path(7));
    require(whole.open(QIODevice::ReadOnly), "read");
    const QByteArray content = whole.readAll();
    refused(QStringLiteral("half.vdb"), content.left(content.size() / 2));
    refused(QStringLiteral("head.vdb"), content.left(100));
    error.clear();
    check(!VolumeFiles().frame(volumeFile(directory.filePath(QStringLiteral("gone.vdb"))), 1, 0, &error) && !error.isEmpty(), "a file that is not there: " + error);
    error.clear();
    check(!writeVolumeFile(directory.filePath(QStringLiteral("no/such/folder/a.vdb")), source, nullptr, &error) && !error.isEmpty(), "nowhere to write: " + error);
    SimulationFrame nothing;
    nothing.volumes.emplace_back().grid = source.volumes[0].grid;
    check(writeVolumeFile(directory.filePath(QStringLiteral("nothing.vdb")), nothing, nullptr, &error), "an empty volume is a file as well " + error);
}

#endif

// The nodes, from the graph to a frame.
struct Graph {
    EffectStack stack;
    int subnet = 0;
    int input = 0;
    int emitter = 0;
    int output = 0;

    Graph() {
        subnet = add("simulation.subnet", 0);
        for (const int index : stack.nodesIn(subnet)) {
            const int id = stack.instances()[static_cast<std::size_t>(index)].nodeId;
            const auto op = SimulationGraph::opOf(stack, id);
            (op == SimulationOp::Input ? input : op == SimulationOp::Output ? output : emitter) = id;
        }
    }
    int add(const char* effect) { return add(effect, subnet); }
    int add(const char* effect, int container) {
        EffectInstance node = EffectStack::instanceOf(QLatin1String(effect));
        require(!node.effectId.isEmpty(), QStringLiteral("the catalog has %1").arg(QLatin1String(effect)));
        node.container = container;
        return stack.instances()[static_cast<std::size_t>(stack.addUnconnected(std::move(node)))].nodeId;
    }
    void set(int node, int value, float to) {
        const int index = stack.indexOfNode(node);
        EffectInstance changed = stack.instances()[static_cast<std::size_t>(index)];
        changed.completeValues();
        changed.values[static_cast<std::size_t>(value)] = to;
        require(stack.setValues(index, changed.values), "a value is set");
    }
    void wire(int from, int to, int port = EffectPorts::Main) { require(stack.connect(from, to, port), QStringLiteral("wire %1 to %2").arg(from).arg(to)); }
    std::shared_ptr<const SceneRecipe> recipe(int frame, std::size_t* node) const {
        EffectContext context;
        context.frame = context.sourceFrame = frame;
        context.totalFrames = 100;
        context.rate = FrameRate(24, 1);
        context.timelineSize = context.pictureSize = QSize(1920, 1080);
        return stack.simulationOf(subnet, context, node);
    }
};

#ifdef FX_WITH_OPENVDB
// A cloud that stands still is read and loaded once, a sequence whenever its file changes.
void testStillVolume(Lab& lab) {
    const auto volume = std::make_shared<VolumeFrame>(scattered(1).volumes[0]);
    const auto after = std::make_shared<VolumeFrame>(scattered(3).volumes[0]);
    SimulationState state;
    int loads = 0;
    for (int i = 0; i < 6; ++i) {
        SimulationStep step;
        step.volumes.resize(1);
        step.volumes[0].file = i < 4 ? 1 : 2;
        step.volumes[0].load = [&, i]() -> std::shared_ptr<const VolumeFrame> {
            ++loads;
            return i < 4 ? volume : after;
        };
        const SimulationSolver::Grids grids{{volume->grid}, {}};
        lab.advance(step, i == 0 ? &grids : nullptr, &state);
        const VolumeFrame shown = lab.frame(state).volumes[0];
        const VolumeFrame& wanted = i < 4 ? *volume : *after;
        check(shown.bricks == wanted.bricks && shown.scalars == wanted.scalars, QStringLiteral("step %1 shows its file").arg(i));
    }
    check(loads == 2, QStringLiteral("two files are loaded twice in six steps, not %1 times").arg(loads));
    lab.drop(state);
}
#endif

void testNodes(const std::shared_ptr<VulkanContext>& context) {
    QTemporaryDir directory;
    SimulationStore store(directory.path());
    SceneFrameSource frames(nullptr, VulkanContext::Queue::Graphics, context, store);
    const auto simulate = [&](const Graph& graph, int step, SimulationFrame* out) {
        QString error;
        std::size_t node = 0;
        for (int i = 0; i <= step; ++i) {
            const auto recipe = graph.recipe(i, &node);
            RigidFrameHandle bodies;
            require(recipe && frames.simulate(*recipe, node, {}, out, &bodies, &error), "simulated " + error);
        }
    };
    // emitter -> Advect -> Spawn -> Age -> output; emitter -> ParticleSource -> VolumeCollision -> solver
    Graph graph;
    const int advect = graph.add("simulation.volumeAdvect");
    const int children = graph.add("simulation.particleSpawn");
    const int age = graph.add("simulation.particleAge");
    const int feed = graph.add("simulation.particleVolumeSource");
    const int obstacle = graph.add("simulation.volumeCollision");
    const int solver = graph.add("simulation.volumeSolver");
    const int mesh = graph.add("scene3d.mesh", 0);
    graph.set(solver, SolverValues::Resolution, 0.0F);
    graph.wire(mesh, graph.subnet);
    graph.wire(graph.emitter, advect);
    graph.wire(advect, children);
    graph.wire(children, age);
    graph.wire(age, graph.output);
    graph.wire(graph.emitter, feed, EffectPorts::Second);
    graph.wire(feed, obstacle);
    graph.wire(graph.input, obstacle, EffectPorts::Second);
    graph.wire(obstacle, solver);
    graph.wire(solver, graph.output, EffectPorts::Second);
    graph.wire(solver, advect, EffectPorts::Second);
    std::size_t node = 0;
    const auto recipe = graph.recipe(3, &node);
    require(recipe != nullptr, "the graph compiles");
    const SimulationMoment& now = *recipe->nodes[node].simulation->now;
    std::size_t spawned = now.systems.size();
    for (std::size_t i = 0; i < now.systems.size(); ++i) {
        spawned = now.systems[i].parent >= 0 ? i : spawned;
    }
    check(spawned < now.systems.size() && now.systems[spawned].age >= 0, "the children are a system of their own and wear the curves");
    check(now.systems[spawned].forces.empty() && std::any_of(now.systems.begin(), now.systems.end(), [&](const auto& s) {
              return s.forces.size() == 1 && now.rows[static_cast<std::size_t>(s.forces[0])].op == SimulationOp::Advect; }), "the volume takes those before the Advect along");
    check(now.volumes.size() == 1 && now.volumes[0].injections.size() == 1 && !now.volumes[0].injections[0].systems.empty() && now.volumes[0].obstacles.size() == 1 && now.rows[static_cast<std::size_t>(now.volumes[0].obstacles[0])].geometry,
          "particles feed the solver, and the mesh stands in it");
    SimulationFrame frame;
    simulate(graph, 6, &frame);
    check(frame.systems.size() == now.systems.size() && frame.systems[spawned].used > 0, "there are children");
    check(!frame.volumes[0].bricks.empty(), "and smoke from the particles");

    // Both ways at once: what the smoke takes along gives off the smoke.
    Graph loop;
    const int carried = loop.add("simulation.volumeAdvect");
    const int fed = loop.add("simulation.particleVolumeSource");
    const int fire = loop.add("simulation.volumeSolver");
    loop.set(fire, SolverValues::Resolution, 0.0F);
    loop.wire(fire, carried, EffectPorts::Second);
    loop.wire(loop.emitter, carried);
    loop.wire(carried, fed, EffectPorts::Second);
    loop.wire(fed, fire); // closes it
    loop.wire(carried, loop.output);
    loop.wire(fire, loop.output, EffectPorts::Second);
    check(!loop.stack.canConnect(carried, carried) && !loop.stack.connect(carried, loop.emitter), "no other loop is let through");
    const auto both = loop.recipe(3, &node);
    require(both != nullptr, "a loop through the Volume of an Advect compiles");
    const SimulationMoment& coupled = *both->nodes[node].simulation->now;
    check(coupled.systems.size() == 1 && coupled.systems[0].forces.size() == 1 && coupled.volumes.size() == 1 && coupled.volumes[0].injections.size() == 1 && coupled.volumes[0].injections[0].systems == std::vector<std::int32_t>{0},
          "one system, taken along by the volume it feeds");
    SimulationFrame there;
    simulate(loop, 14, &there);
    SimulationFrame again;
    simulate(loop, 14, &again);
    check(!there.volumes[0].bricks.empty() && there.blocks == again.blocks && there.volumes[0].scalars == again.volumes[0].scalars && there.volumes[0].velocity == again.volumes[0].velocity, "the same bits twice");
    const std::vector<ParticleRecord> all = there.records();
    check(std::all_of(all.begin(), all.end(), [](const ParticleRecord& p) { return std::isfinite(p.x) && std::isfinite(p.y) && std::isfinite(p.z); }), "and nothing runs away");
    Graph free = loop; // the volume is fed but takes nobody along
    free.set(carried, AdvectValues::Weight, 0.0F);
    SimulationFrame still;
    simulate(free, 14, &still);
    check(!(there.blocks == still.blocks) && there.volumes[0].scalars != still.volumes[0].scalars, "the flow moves the particles, and with them the smoke they give off");

    // Groups: only those meant are touched.
    Graph grouped = graph;
    grouped.set(children, SpawnValues::Group, 3.0F);
    grouped.set(age, AgeValues::Group, 2.0F);
    const auto unmeant = grouped.recipe(3, &node);
    const SimulationMoment& others = *unmeant->nodes[node].simulation->now;
    check(std::all_of(others.systems.begin(), others.systems.end(), [](const auto& s) { return s.age < 0; }), "an Age for group 2 leaves group 3 alone");
    grouped.set(age, AgeValues::Group, 3.0F);
    const auto regrouped = grouped.recipe(3, &node);
    const SimulationMoment& meant = *regrouped->nodes[node].simulation->now;
    int aged = 0;
    for (const auto& system : meant.systems) {
        aged += system.age >= 0 ? 1 : 0;
    }
    check(aged == 1, "one for group 3 ages the children alone");

#ifdef FX_WITH_OPENVDB
    // A frame out, and through the node back in.
    QString error;
    const QString path = directory.filePath(QStringLiteral("out.0001.vdb"));
    require(writeVolumeFile(path, frame, nullptr, &error), error);
    Graph file;
    const int import = file.add("simulation.volumeFile");
    require(file.stack.setText(file.stack.indexOfNode(import), path), "the path");
    file.wire(import, file.output, EffectPorts::Second);
    SimulationFrame loaded;
    simulate(file, 0, &loaded);
    double wanted = 0.0;
    double got = 0.0;
    const auto sum = [](const VolumeFrame& f, double* out) {
        for (std::size_t i = 0; i < f.scalars.size(); i += 4) {
            qfloat16 h;
            std::memcpy(&h, &f.scalars[i], 2);
            *out += static_cast<double>(static_cast<float>(h));
        }
    };
    sum(frame.volumes[0], &wanted);
    sum(loaded.volumes[0], &got);
    check(wanted > 0.0 && near(got / wanted, 1.0, 1e-3) && near(loaded.volumes[0].grid.voxel, frame.volumes[0].grid.voxel, 1e-6), QStringLiteral("OpenVDB Import shows what was exported: %1 of %2").arg(got).arg(wanted));
#endif
}

} // namespace

int main(int argc, char** argv) {
    QGuiApplication application(argc, argv);
    testCurves();
#ifdef FX_WITH_OPENVDB
    testVolumeFiles();
#else
    std::printf("built without OpenVDB: files skipped\n");
#endif
    QString error;
    const std::shared_ptr<VulkanContext> context = VulkanContext::shared(&error);
    if (!context) {
        std::printf("no Vulkan device, simulations skipped: %s\n", qPrintable(error));
        return finish("particle_volume_coupling_tests");
    }
    {
        Lab lab;
        testSpawn(lab);
        testAge(lab);
        testAdvect(lab);
        testFeeding(lab);
        testObstacles(lab);
        testDecay(lab);
#ifdef FX_WITH_OPENVDB
        testStillVolume(lab);
#endif
    }
    testNodes(context);
    return finish("particle_volume_coupling_tests");
}
