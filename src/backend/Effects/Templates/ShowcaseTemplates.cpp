// Shots in which several systems of a simulation work on each other: what one does is what
// the next one feels.

#include "TemplateParts.h"

#include "backend/Scene3D/Graph/SceneParameters.h"
#include "backend/Scene3D/Math/Matrix4.h"

#include <algorithm>
#include <cmath>
#include <utility>

namespace {

using namespace TemplateParts;
using SceneValues::MeshSourceKind;
using Rgb = GraphWriter::Rgb;

struct Room { // a container, its nodes until leave()
    int container = 0;
    int output = 0;
};
Room enter(GraphWriter& w) {
    Room room;
    room.container = w.enter({{"end", 240.0F}});
    room.output = w.node("simulation.output");
    return room;
}
int mesh(GraphWriter& w, MeshSourceKind source, Vec3 at, Vec3 size, const Rgb& colour, float roughness, float turnX = 0.0F, float turnY = 0.0F) {
    const int made = w.node("scene3d.mesh", {{"source", static_cast<float>(source)}, {"translateX", at.x}, {"translateY", at.y}, {"translateZ", at.z}, {"rotateX", turnX}, {"rotateY", turnY},
                                             {"scaleX", size.x}, {"scaleY", size.y}, {"scaleZ", size.z}, {"roughness", roughness}});
    w.colour(made, "color", colour);
    return made;
}
int ground(GraphWriter& w, const Rgb& colour, float roughness) { return mesh(w, MeshSourceKind::Plane, {}, {60.0F, 1.0F, 60.0F}, colour, roughness); }
int body(GraphWriter& w, int geometry, int before, GraphWriter::Values values) {
    const int made = w.node("simulation.rigidObject", values);
    w.wire(geometry, made, EffectPorts::Second);
    if (before != 0) {
        w.wire(before, made);
    }
    return made;
}
int sun(GraphWriter& w, const Rgb& colour, float intensity, float down, float round, float shadows = 1.0F) {
    const int light = w.node("scene3d.light", {{"intensity", intensity}, {"rotateX", down}, {"rotateY", round}, {"shadows", shadows}});
    w.colour(light, "color", colour);
    return light;
}
int lamp(GraphWriter& w, const Rgb& colour, float intensity, Vec3 at) {
    const int light = w.node("scene3d.light", {{"type", 1.0F}, {"intensity", intensity}, {"translateX", at.x}, {"translateY", at.y}, {"translateZ", at.z}, {"shadowSoftness", 0.03F}});
    w.colour(light, "color", colour);
    return light;
}
int camera(GraphWriter& w, Vec3 at, float down, float round, float lens) {
    return w.node("scene3d.camera", {{"translateX", at.x}, {"translateY", at.y}, {"translateZ", at.z}, {"rotateX", down}, {"rotateY", round}, {"focalLength", lens}});
}
int seen(GraphWriter& w, const Room& room, int around) {
    return both(w, both(w, GraphWriter::output(room.container, SimulationOutput::Particles), GraphWriter::output(room.container, SimulationOutput::Volume)), around);
}

// Rope, bodies, dust: a ball on a rope, which the solver of the rope holds, breaks a glued
// wall; what breaks gives dust, which the falling pieces stir.
int wreckingBall(GraphWriter& w) {
    constexpr Vec3 Hook{-0.35F, 4.7F, 0.0F};
    constexpr float Length = 3.3F;
    constexpr float Radius = 0.42F;
    const float lean = 1.15F;
    const Vec3 way{-std::sin(lean), -std::cos(lean), 0.0F};
    const Vec3 end = Hook + way * Length;
    const Room room = enter(w);

    const int wall = body(w, mesh(w, MeshSourceKind::Cube, {0.65F, 1.1F, 0.0F}, {0.24F, 2.2F, 3.4F}, {0.3F, 0.12F, 0.075F}, 0.9F), 0, {{"density", 900.0F}, {"friction", 0.8F}, {"bounce", 0.05F}});
    const int cut = w.after(wall, "simulation.voronoiFracture", {{"pieces", 320.0F}, {"splinters", 0.25F}, {"own", 1.0F}});
    w.colour(cut, "insideColor", {0.42F, 0.26F, 0.19F});
    const int glue = w.after(cut, "simulation.rigidConstraint", {{"breakImpulse", 2.0F}});
    const int ball = body(w, mesh(w, MeshSourceKind::Sphere, end + way * Radius, {2.0F * Radius, 2.0F * Radius, 2.0F * Radius}, {0.09F, 0.09F, 0.1F}, 0.35F), glue,
                          {{"density", 6500.0F}, {"group", 2.0F}, {"linearDamping", 0.0F}});
    const int solver = w.after(ball, "simulation.rigidSolver", {{"substeps", 4.0F}});
    w.wire(solver, room.output, EffectPorts::Mask);

    const int rope = w.node("simulation.deformable", {{"kind", 1.0F}, {"detail", 0.1F}, {"line", 20.0F}, {"radius", 0.03F}, {"pull", 1.0e7F}, {"fromX", Hook.x}, {"fromY", Hook.y}, {"toX", end.x}, {"toY", end.y}, {"roughness", 0.5F}});
    w.colour(rope, "color", {0.12F, 0.1F, 0.08F});
    const int hook = w.after(rope, "simulation.deformablePin", {{"place", 2.0F}});
    const int held = w.after(hook, "simulation.deformablePin", {{"place", 3.0F}, {"to", 2.0F}});
    const int bends = w.after(held, "simulation.deformerSolver", {{"substeps", 90.0F}, {"gusts", 0.0F}});
    w.wire(solver, bends, EffectPorts::Second);
    w.wire(bends, room.output, EffectPorts::Deformables);

    const int splinters = w.after(solver, "simulation.rigidDebris", {{"amount", 30.0F}, {"most", 60000.0F}, {"life", 1.6F}, {"speed", 1.8F}, {"look", 0.0F}, {"sizeBirth", 0.014F}, {"sizeDeath", 0.008F}});
    w.colour(splinters, "colorBirth", {0.45F, 0.27F, 0.2F});
    w.colour(splinters, "colorDeath", {0.4F, 0.25F, 0.2F});
    const int falling = w.after(w.after(splinters, "simulation.particleForce"), "simulation.particleCollision", {{"source", 1.0F}});
    w.wire(falling, room.output);
    const int dust = w.node("simulation.particleVolumeSource", {{"radius", 0.08F}, {"density", 3.5F}, {"temperature", 0.3F}, {"velocity", 0.5F}});
    w.wire(falling, dust, EffectPorts::Second);
    const int air = w.after(dust, "simulation.volumeSolver", {{"centreX", 0.4F}, {"centreY", 1.7F}, {"sizeX", 11.0F}, {"sizeY", 3.4F}, {"sizeZ", 9.0F}, {"resolution", 1.0F}, {"buoyancy", 1.0F}, {"dissipation", 0.9F},
                                                              {"vorticity", 3.0F}, {"thickness", 3.0F}, {"fire", 0.0F}, {"scattering", 0.85F}, {"expand", 0.0F}, {"push", 0.0F}});
    w.colour(air, "smokeColor", {0.72F, 0.6F, 0.5F});
    w.wire(solver, air, EffectPorts::Second);
    w.wire(air, room.output, EffectPorts::Second);
    w.leave();

    // The crane it hangs from.
    const int crane = both(w, mesh(w, MeshSourceKind::Cube, Hook + Vec3{0.0F, 0.1F, -1.2F}, {0.16F, 0.16F, 2.8F}, {0.75F, 0.5F, 0.06F}, 0.5F),
                           mesh(w, MeshSourceKind::Cube, {Hook.x, 2.4F, -2.6F}, {0.24F, 4.9F, 0.24F}, {0.75F, 0.5F, 0.06F}, 0.5F));
    const int scene = seen(w, room, both(w, crane, ground(w, {0.2F, 0.19F, 0.18F}, 0.9F)));
    const int view = camera(w, {-2.9F, 1.7F, 7.4F}, -2.0F, -20.0F, 30.0F);
    return shoot(w, scene, view, {sun(w, {1.0F, 0.86F, 0.68F}, 1.5F, -32.0F, -62.0F), sky(w, {0.45F, 0.6F, 0.85F}, {0.2F, 0.17F, 0.15F}, 0.45F)},
                 w.over(w.solid({0.24F, 0.33F, 0.46F}), w.solid({0.62F, 0.5F, 0.4F}), w.node("mask.gradient", {{"centerY", 0.52F}, {"length", w.pixels(700.0F)}})), {{"ambient", 0.0F}});
}

// Fire, a front of pressure, bodies and cloth: the charge bursts a block, its front throws
// crates that nothing else touches, and its wind blows two banners.
int blastFront(GraphWriter& w) {
    constexpr double Hit = 0.6;
    const float from = std::max(1.0F, static_cast<float>(std::lround(Hit * w.framesPerSecond())));
    const Room room = enter(w);
    const int block = body(w, mesh(w, MeshSourceKind::Cube, {0.0F, 0.45F, 0.0F}, {0.9F, 0.9F, 0.9F}, {0.36F, 0.35F, 0.34F}, 0.85F), 0, {{"density", 1800.0F}, {"friction", 0.7F}});
    const int cut = w.after(block, "simulation.voronoiFracture", {{"pieces", 160.0F}, {"splinters", 0.25F}, {"own", 1.0F}});
    const int glue = w.after(cut, "simulation.rigidConstraint", {{"breakImpulse", 6.0F}});
    int bodies = w.after(glue, "simulation.rigidForce", {{"kind", 6.0F}, {"strength", 6.0F}, {"positionY", 0.25F}, {"from", from}, {"frames", 2.0F}, {"group", 1.0F}});
    constexpr float Crates[7][3] = {{-1.9F, 0.2F, 0.7F}, {-1.85F, 0.6F, 0.7F}, {-2.35F, 0.2F, 0.5F}, {1.8F, 0.2F, 0.8F}, {2.25F, 0.2F, 0.6F}, {2.0F, 0.6F, 0.7F}, {2.05F, 1.0F, 0.7F}};
    for (int i = 0; i < 7; ++i) {
        const float* at = Crates[i];
        bodies = body(w, mesh(w, MeshSourceKind::Cube, {at[0], at[1], at[2]}, {0.4F, 0.4F, 0.4F}, {0.5F, 0.34F, 0.17F}, 0.8F, 0.0F, 13.0F * static_cast<float>(i)), bodies, {{"density", 22.0F}, {"group", 2.0F}, {"friction", 0.6F}});
    }
    const int solver = w.after(bodies, "simulation.rigidSolver");
    w.wire(solver, room.output, EffectPorts::Mask);
    const int sparks = w.after(solver, "simulation.rigidDebris", {{"trigger", 0.0F}, {"amount", 70.0F}, {"most", 50000.0F}, {"life", 1.3F}, {"speed", 3.2F}, {"look", 2.0F}, {"sizeBirth", 0.012F}, {"sizeDeath", 0.004F}, {"emission", 6.0F}, {"streak", 0.02F}});
    w.colour(sparks, "colorBirth", {1.0F, 0.7F, 0.32F});
    w.colour(sparks, "colorDeath", {0.8F, 0.12F, 0.02F});
    const int falling = w.after(w.after(sparks, "simulation.particleForce"), "simulation.particleCollision", {{"source", 1.0F}});
    w.wire(falling, room.output);

    const int charge = w.node("simulation.volumeSource", {{"positionY", 0.45F}, {"sizeX", 0.8F}, {"sizeY", 0.8F}, {"sizeZ", 0.8F}, {"density", 0.0F}, {"temperature", 0.0F}, {"noise", 0.6F}});
    for (const auto& [value, strength] : {std::pair("fuel", 46.0F), std::pair("temperature", 34.0F), std::pair("density", 12.0F)}) {
        w.key(charge, value, Hit - 0.05, 0.0F, KeyframeInterpolation::Hold);
        w.key(charge, value, Hit, strength, KeyframeInterpolation::Linear);
        w.key(charge, value, Hit + 0.2, 0.0F, KeyframeInterpolation::Hold);
    }
    const int front = w.after(charge, "simulation.shockwave", {{"positionY", 0.4F}, {"start", static_cast<float>(Hit)}, {"speed", 22.0F}, {"strength", 70.0F}, {"width", 1.0F}, {"reach", 7.0F}});
    const int trails = w.after(front, "simulation.particleVolumeSource", {{"radius", 0.05F}, {"density", 6.0F}, {"temperature", 1.0F}, {"velocity", 0.4F}});
    w.wire(falling, trails, EffectPorts::Second);
    const int air = w.after(trails, "simulation.volumeSolver", {{"centreY", 1.8F}, {"sizeX", 6.0F}, {"sizeY", 3.6F}, {"sizeZ", 4.0F}, {"resolution", 1.0F}, {"dissipation", 0.9F}, {"cooling", 0.9F}, {"buoyancy", 6.0F}, {"vorticity", 5.0F},
                                                                {"turbulence", 2.0F}, {"burn", 4.0F}, {"heat", 4.0F}, {"soot", 0.8F}, {"thickness", 9.0F}, {"fire", 9.0F}, {"expand", 0.0F}});
    w.colour(air, "smokeColor", {0.26F, 0.24F, 0.22F});
    w.wire(solver, air, EffectPorts::Second);
    w.wire(air, room.output, EffectPorts::Second);

    // Turned by 90 degrees they hang; their upper edges are held.
    int cloth = 0;
    for (const float side : {-1.0F, 1.0F}) {
        const int banner = w.node("simulation.deformable", {{"sheet", 0.22F}, {"detail", 0.04F}, {"stretch", 3000.0F}, {"damping", 0.3F}});
        w.wire(mesh(w, MeshSourceKind::Plane, {1.55F * side, 2.1F, -0.9F}, {1.1F, 1.0F, 1.9F}, {0.62F, 0.03F, 0.03F}, 0.75F, 90.0F), banner, EffectPorts::Second);
        if (cloth != 0) {
            w.wire(cloth, banner);
        }
        cloth = w.after(banner, "simulation.deformablePin", {{"place", 1.0F}, {"positionX", 1.55F * side}, {"positionY", 3.05F}, {"positionZ", -0.9F}, {"sizeX", 1.3F}, {"sizeY", 0.06F}, {"sizeZ", 0.2F}});
    }
    const int bends = w.after(cloth, "simulation.deformerSolver", {{"windZ", 0.8F}, {"gusts", 0.8F}, {"substeps", 24.0F}});
    w.wire(solver, bends, EffectPorts::Second);
    w.wire(air, bends, EffectPorts::Mask);
    w.wire(bends, room.output, EffectPorts::Deformables);
    w.leave();

    const int posts = both(w, mesh(w, MeshSourceKind::Cube, {-1.55F, 3.08F, -0.9F}, {1.4F, 0.07F, 0.07F}, {0.1F, 0.1F, 0.11F}, 0.4F), mesh(w, MeshSourceKind::Cube, {1.55F, 3.08F, -0.9F}, {1.4F, 0.07F, 0.07F}, {0.1F, 0.1F, 0.11F}, 0.4F));
    const int legs = both(w, mesh(w, MeshSourceKind::Cube, {-2.25F, 1.55F, -0.9F}, {0.08F, 3.1F, 0.08F}, {0.1F, 0.1F, 0.11F}, 0.4F), mesh(w, MeshSourceKind::Cube, {2.25F, 1.55F, -0.9F}, {0.08F, 3.1F, 0.08F}, {0.1F, 0.1F, 0.11F}, 0.4F));
    const int scene = seen(w, room, both(w, both(w, posts, legs), ground(w, {0.16F, 0.155F, 0.15F}, 0.8F)));
    const int flash = lamp(w, {1.0F, 0.55F, 0.2F}, 0.0F, {0.0F, 1.0F, 0.5F});
    w.key(flash, "intensity", Hit - 0.05, 0.0F, KeyframeInterpolation::Hold);
    w.key(flash, "intensity", Hit, 16.0F);
    w.key(flash, "intensity", Hit + 1.4, 0.4F);
    const int view = camera(w, {0.5F, 1.55F, 6.6F}, 1.0F, 4.0F, 30.0F);
    const int render = shoot(w, scene, view, {sun(w, {0.7F, 0.8F, 1.0F}, 0.7F, -40.0F, 35.0F), flash, sky(w, {0.3F, 0.4F, 0.6F}, {0.09F, 0.08F, 0.08F}, 0.4F)}, w.solid({0.05F, 0.065F, 0.09F}), {{"ambient", 0.0F}});
    return w.after(render, "stylize.glow", {{"threshold", 1.0F}, {"radius", w.pixels(70.0F)}, {"intensity", 0.3F}});
}

// Sea, liquid and bodies: crates fall into a swell, throw up spray, float and drift; round
// the simulated part the sea goes on to the horizon.
int stormCargo(GraphWriter& w) {
    const Room room = enter(w);
    constexpr float Crates[6][5] = {{-1.3F, 1.3F, 0.3F, 0.8F, 20.0F}, {0.5F, 2.3F, -0.5F, 0.9F, -35.0F}, {1.7F, 3.6F, 0.7F, 0.7F, 50.0F}, {-0.4F, 4.9F, 1.1F, 0.75F, 10.0F}, {-2.0F, 6.4F, -0.8F, 0.8F, 70.0F}, {1.0F, 8.2F, 0.2F, 0.95F, -15.0F}};
    int bodies = 0;
    for (const float* at : Crates) {
        const bool barrel = at[3] < 0.76F;
        bodies = body(w, mesh(w, barrel ? MeshSourceKind::Sphere : MeshSourceKind::Cube, {at[0], at[1], at[2]}, {at[3], at[3], at[3]}, barrel ? Rgb{0.75F, 0.16F, 0.03F} : Rgb{0.46F, 0.3F, 0.15F}, barrel ? 0.35F : 0.75F, 0.4F * at[4], at[4]),
                      bodies, {{"density", barrel ? 180.0F : 380.0F}, {"spinX", at[4]}, {"spinZ", -at[4]}});
    }
    const int solver = w.after(bodies, "simulation.rigidSolver", {{"ground", 0.0F}});
    w.wire(solver, room.output, EffectPorts::Mask);
    const int sea = w.node("simulation.oceanSpectrum", {{"windSpeed", 11.0F}, {"direction", 20.0F}, {"fetch", 12.0F}, {"choppiness", 1.2F}, {"patch", 90.0F}, {"cell", 0.16F}, {"cells", 2.0F}, {"extent", 2.0F}, {"blend", 0.8F}, {"foamCusp", 0.7F}});
    const int liquid = w.after(sea, "simulation.liquidSolver", {{"centreY", 0.2F}, {"sizeX", 8.0F}, {"sizeY", 5.0F}, {"sizeZ", 6.0F}, {"separation", 0.045F}});
    w.wire(solver, liquid, EffectPorts::Second);
    const int surface = w.after(liquid, "simulation.liquidSurface", {{"smoothing", 6.0F}, {"depth", 2.2F}, {"foam", 0.8F}, {"roughness", 0.03F}});
    w.colour(surface, "color", {0.05F, 0.26F, 0.3F});
    w.wire(surface, room.output, EffectPorts::Liquid);
    w.wire(w.after(liquid, "simulation.whitewater", {{"amount", 60.0F}, {"spray", 0.9F}, {"bubbles", 0.3F}, {"slowest", 1.2F}, {"life", 1.8F}, {"sizeBirth", 0.02F}, {"sizeDeath", 0.006F}, {"opacity", 0.6F}}), room.output);
    w.leave();
    const int scene = GraphWriter::output(room.container, SimulationOutput::Particles);
    const int view = camera(w, {0.4F, 2.2F, 9.2F}, -9.0F, 2.0F, 32.0F);
    w.drive(view, "translateY", QStringLiteral("value+0.12*sin(time*0.9)"));
    w.drive(view, "rotateZ", QStringLiteral("value+1.1*sin(time*0.7+1)"));
    const int air = w.over(w.solid({0.2F, 0.26F, 0.33F}), w.solid({0.62F, 0.6F, 0.56F}), w.node("mask.gradient", {{"centerY", 0.36F}, {"length", w.pixels(620.0F)}}));
    return shoot(w, scene, view, {sun(w, {1.0F, 0.88F, 0.72F}, 1.5F, -24.0F, 150.0F), sky(w, {0.42F, 0.52F, 0.64F}, {0.4F, 0.4F, 0.4F}, 0.9F)}, air, {{"ambient", 0.0F}});
}

// Bodies, sand and dust: letters fall into a bed of sand, sink in and lean, and what they
// hit drifts off in the wind of a field.
int sandTitle(GraphWriter& w) {
    const Room room = enter(w);
    const int text = w.node("scene3d.text", {{"size", 0.55F}, {"depth", 0.2F}, {"bold", 1.0F}, {"bevelWidth", 0.01F}, {"translateY", 0.85F}, {"rotateX", -6.0F}, {"roughness", 0.28F}, {"metallic", 1.0F}, {"tracking", 0.1F}});
    w.say(text, tr("DESERT"));
    w.colour(text, "color", {0.95F, 0.68F, 0.3F});
    const int letters = body(w, text, 0, {{"packed", 1.0F}, {"density", 190.0F}, {"friction", 0.7F}});
    const int solver = w.after(letters, "simulation.rigidSolver", {{"substeps", 4.0F}});
    w.wire(solver, room.output, EffectPorts::Mask);
    const int bed = w.node("simulation.liquidSource", {{"positionY", 0.15F}, {"positionZ", 0.4F}, {"sizeX", 4.9F}, {"sizeY", 0.28F}, {"sizeZ", 3.1F}});
    const int heap = w.after(bed, "simulation.liquidSource", {{"shape", 1.0F}, {"positionX", 1.35F}, {"positionY", 0.36F}, {"positionZ", -0.9F}, {"sizeX", 1.6F}, {"sizeY", 0.6F}, {"sizeZ", 0.9F}});
    const int sand = w.after(heap, "simulation.granularSolver", {{"centreY", 0.6F}, {"centreZ", 0.4F}, {"sizeX", 5.0F}, {"sizeY", 1.2F}, {"sizeZ", 3.2F}, {"separation", 0.0175F}, {"most", 1500000.0F}, {"friction", 33.0F}, {"sizeBirth", 0.017F}, {"sizeDeath", 0.017F}, {"sizeVariation", 0.5F}});
    w.colour(sand, "colorBirth", {0.78F, 0.52F, 0.27F});
    w.colour(sand, "colorDeath", {0.62F, 0.39F, 0.19F});
    w.wire(solver, sand, EffectPorts::Second);

    // A field of streaks blows over it all, for the dust that flies and the air.
    const int wind = w.node("simulation.fieldExpression");
    w.say(wind, QStringLiteral("vec(2.2, 0.15, 0) + curl(pos * 1.4, time * 0.5) * 1.3"));
    const int blown = w.node("simulation.particleEmitter", {{"shape", 1.0F}, {"positionX", -1.0F}, {"positionY", 0.38F}, {"sizeX", 4.6F}, {"sizeY", 0.05F}, {"sizeZ", 2.6F}, {"rate", 26000.0F}, {"most", 90000.0F}, {"life", 2.2F}, {"speed", 0.2F}, {"look", 1.0F},
                                                            {"sizeBirth", 0.004F}, {"sizeDeath", 0.003F}, {"opacity", 0.5F}});
    w.colour(blown, "colorBirth", {0.85F, 0.6F, 0.34F});
    w.colour(blown, "colorDeath", {0.8F, 0.58F, 0.36F});
    const int drift = w.after(blown, "simulation.particleForce", {{"kind", 7.0F}, {"strength", 1.0F}, {"response", 3.0F}});
    w.wire(wind, drift, EffectPorts::Second);
    const int grains = w.after(sand, "simulation.particleMerge");
    w.wire(drift, grains, EffectPorts::Second);
    w.wire(grains, room.output);
    const int haze = w.node("simulation.particleVolumeSource", {{"radius", 0.09F}, {"density", 0.07F}, {"temperature", 0.0F}, {"velocity", 0.5F}});
    w.wire(drift, haze, EffectPorts::Second);
    const int push = w.after(haze, "simulation.volumeForce", {{"kind", 6.0F}, {"strength", 1.0F}, {"response", 2.0F}});
    w.wire(wind, push, EffectPorts::Second);
    const int air = w.after(push, "simulation.volumeSolver", {{"centreY", 0.9F}, {"sizeX", 5.4F}, {"sizeY", 1.8F}, {"sizeZ", 2.4F}, {"resolution", 0.0F}, {"buoyancy", 0.0F}, {"dissipation", 0.6F}, {"thickness", 1.4F}, {"fire", 0.0F}, {"scattering", 0.9F}, {"push", 0.0F}, {"expand", 0.0F}});
    w.colour(air, "smokeColor", {0.85F, 0.66F, 0.45F});
    w.wire(solver, air, EffectPorts::Second);
    w.wire(air, room.output, EffectPorts::Second);
    w.leave();

    const int scene = seen(w, room, ground(w, {0.6F, 0.38F, 0.2F}, 0.95F));
    const int view = camera(w, {-0.2F, 0.66F, 3.25F}, -1.0F, 0.0F, 40.0F);
    w.key(view, "translateX", 0.0, -0.25F, KeyframeInterpolation::Linear);
    w.key(view, "translateX", 8.0, 0.25F, KeyframeInterpolation::Linear);
    const int air2 = w.over(w.solid({0.62F, 0.42F, 0.28F}), w.solid({0.26F, 0.33F, 0.42F}), w.node("mask.gradient", {{"centerY", 0.3F}, {"length", w.pixels(700.0F)}}));
    return shoot(w, scene, view, {sun(w, {1.0F, 0.78F, 0.55F}, 1.5F, -24.0F, -52.0F), sky(w, {0.5F, 0.45F, 0.5F}, {0.4F, 0.26F, 0.16F}, 0.6F)}, air2, {{"ambient", 0.0F}});
}

// One field for all: the same expression carries embers, stirs smoke, blows ribbons and
// turns bodies that weigh nothing.
int oneField(GraphWriter& w) {
    const Room room = enter(w);
    const int field = w.node("simulation.fieldExpression", {{"a", 1.5F}, {"b", 1.3F}, {"c", 1.1F}});
    // Round the middle, back to it from afar, with swirls: a, b and c are their strengths.
    w.say(field, QStringLiteral("p = pos - vec(0, 1.6, 0);\nr = length(vec(p.x, 0, p.z));\nvec(-p.z, 0, p.x) / (0.35 + r) * a - p * smoothstep(1, 2.4, length(p)) * b + curl(pos * 1.1, time * 0.35) * c"));

    const int embers = w.node("simulation.particleEmitter", {{"shape", 2.0F}, {"positionY", 1.6F}, {"sizeX", 2.6F}, {"sizeY", 2.2F}, {"sizeZ", 2.6F}, {"rate", 90000.0F}, {"most", 380000.0F}, {"life", 4.0F}, {"speed", 0.1F}, {"spread", 180.0F}, {"look", 2.0F},
                                                             {"sizeBirth", 0.006F}, {"sizeDeath", 0.004F}, {"emission", 1.4F}, {"opacity", 0.4F}, {"streak", 0.02F}});
    w.colour(embers, "colorBirth", {1.0F, 0.3F, 0.04F});
    w.colour(embers, "colorDeath", {0.9F, 0.06F, 0.02F});
    const int carried = w.after(embers, "simulation.particleForce", {{"kind", 7.0F}, {"strength", 1.0F}, {"response", 5.0F}});
    w.wire(field, carried, EffectPorts::Second);
    w.wire(carried, room.output);

    const int wisps = w.node("simulation.volumeSource", {{"shape", 1.0F}, {"positionY", 1.3F}, {"sizeX", 1.9F}, {"sizeY", 1.2F}, {"sizeZ", 1.9F}, {"density", 0.8F}, {"temperature", 0.0F}, {"noise", 0.9F}});
    const int stirred = w.after(wisps, "simulation.volumeForce", {{"kind", 6.0F}, {"strength", 1.0F}, {"response", 4.0F}});
    w.wire(field, stirred, EffectPorts::Second);
    const int air = w.after(stirred, "simulation.volumeSolver", {{"centreY", 1.6F}, {"sizeX", 3.8F}, {"sizeY", 3.2F}, {"sizeZ", 3.8F}, {"resolution", 0.0F}, {"buoyancy", 0.0F}, {"dissipation", 0.8F}, {"vorticity", 3.0F}, {"thickness", 1.0F}, {"fire", 0.0F},
                                                                 {"scattering", 0.9F}, {"expand", 0.0F}, {"push", 0.0F}});
    w.colour(air, "smokeColor", {0.35F, 0.6F, 0.95F});
    w.wire(air, room.output, EffectPorts::Second);

    int ribbons = 0;
    for (int i = 0; i < 4; ++i) {
        const float turn = 1.5708F * static_cast<float>(i) + 0.5F;
        const Vec3 at{1.25F * std::cos(turn), 1.75F, 1.25F * std::sin(turn)};
        const int ribbon = w.node("simulation.deformable", {{"sheet", 0.12F}, {"detail", 0.035F}, {"stretch", 1500.0F}, {"damping", 0.3F}});
        w.wire(mesh(w, MeshSourceKind::Plane, at, {0.2F, 1.0F, 2.2F}, i % 2 == 0 ? Rgb{0.85F, 0.3F, 0.06F} : Rgb{0.06F, 0.2F, 0.75F}, 0.45F, 90.0F), ribbon, EffectPorts::Second);
        if (ribbons != 0) {
            w.wire(ribbons, ribbon);
        }
        ribbons = w.after(ribbon, "simulation.deformablePin", {{"place", 1.0F}, {"positionX", at.x}, {"positionY", at.y + 1.1F}, {"positionZ", at.z}, {"sizeX", 0.3F}, {"sizeY", 0.05F}, {"sizeZ", 0.1F}});
    }
    const int bends = w.after(ribbons, "simulation.deformerSolver", {{"gravityY", -2.0F}, {"gusts", 0.0F}, {"substeps", 20.0F}});
    w.wire(field, bends, EffectPorts::Motion);
    w.wire(bends, room.output, EffectPorts::Deformables);

    int bodies = 0;
    for (int i = 0; i < 6; ++i) {
        const float turn = 1.0472F * static_cast<float>(i);
        const float size = 0.16F + 0.03F * static_cast<float>(i % 3);
        bodies = body(w, mesh(w, i % 2 == 0 ? MeshSourceKind::Cube : MeshSourceKind::Sphere, {0.65F * std::cos(turn), 1.2F + 0.16F * static_cast<float>(i), 0.65F * std::sin(turn)}, {size, size, size}, {0.8F, 0.8F, 0.82F}, 0.18F, 20.0F * static_cast<float>(i)),
                      bodies, {{"density", 300.0F}, {"spinY", 90.0F}, {"spinX", 60.0F}, {"angularDamping", 0.0F}});
    }
    const int moved = w.after(bodies, "simulation.rigidForce", {{"kind", 7.0F}, {"strength", 1.0F}, {"response", 2.5F}});
    w.wire(field, moved, EffectPorts::Second);
    const int solver = w.after(moved, "simulation.rigidSolver", {{"gravityY", 0.0F}, {"ground", 0.0F}});
    w.wire(solver, room.output, EffectPorts::Mask);
    w.wire(solver, bends, EffectPorts::Second);
    w.leave();

    const int scene = seen(w, room, ground(w, {0.02F, 0.022F, 0.03F}, 0.25F));
    const int view = camera(w, {0.0F, 1.75F, 5.6F}, -2.0F, 0.0F, 34.0F);
    const int render = shoot(w, scene, view, {lamp(w, {1.0F, 0.45F, 0.12F}, 4.0F, {-2.6F, 3.2F, 1.8F}), lamp(w, {0.15F, 0.4F, 1.0F}, 6.0F, {2.8F, 2.0F, -1.6F}), sky(w, {0.05F, 0.07F, 0.12F}, {0.01F, 0.01F, 0.015F}, 0.6F)}, w.solid({0.006F, 0.008F, 0.014F}), {{"ambient", 0.0F}});
    return w.after(render, "stylize.glow", {{"threshold", 0.8F}, {"radius", w.pixels(60.0F)}, {"intensity", 0.35F}});
}

// Soft bodies, cloth, bodies, embers and haze in traced light: balls of jelly and a ball of
// steel fall into a net and push each other about in it.
int softLanding(GraphWriter& w) {
    const Room room = enter(w);
    const int net = w.node("simulation.deformable", {{"sheet", 2.0F}, {"detail", 0.035F}, {"stretch", 4000.0F}, {"bend", 0.002F}, {"damping", 1.2F}, {"thickness", 0.03F}});
    w.wire(mesh(w, MeshSourceKind::Plane, {0.0F, 0.85F, 0.0F}, {2.0F, 1.0F, 2.0F}, {0.8F, 0.78F, 0.74F}, 0.7F), net, EffectPorts::Second);
    int held = net;
    for (const Vec3& corner : {Vec3{-1.0F, 0.85F, -1.0F}, Vec3{1.0F, 0.85F, -1.0F}, Vec3{-1.0F, 0.85F, 1.0F}, Vec3{1.0F, 0.85F, 1.0F}}) {
        held = w.after(held, "simulation.deformablePin", {{"positionX", corner.x}, {"positionY", corner.y}, {"positionZ", corner.z}, {"sizeX", 0.3F}, {"sizeY", 0.3F}, {"sizeZ", 0.3F}, {"group", 1.0F}});
    }
    const Rgb colours[] = {{0.8F, 0.08F, 0.1F}, {0.08F, 0.4F, 0.75F}, {0.9F, 0.55F, 0.06F}};
    constexpr Vec3 Places[] = {{-0.35F, 1.35F, 0.1F}, {0.32F, 1.75F, -0.1F}, {-0.05F, 2.3F, 0.15F}};
    for (int i = 0; i < 3; ++i) {
        const int jelly = w.after(held, "simulation.deformable", {{"kind", 2.0F}, {"detail", 0.05F}, {"density", 90.0F}, {"young", 7000.0F}, {"poisson", 0.46F}, {"damping", 0.6F}, {"thickness", 0.05F}, {"group", 2.0F}});
        w.wire(mesh(w, MeshSourceKind::Sphere, Places[i], {0.44F, 0.44F, 0.44F}, colours[i], 0.12F), jelly, EffectPorts::Second);
        held = jelly;
    }
    const int ball = body(w, mesh(w, MeshSourceKind::Sphere, {0.12F, 3.3F, 0.0F}, {0.34F, 0.34F, 0.34F}, {0.9F, 0.9F, 0.92F}, 0.05F), 0, {{"density", 220.0F}});
    const int solver = w.after(ball, "simulation.rigidSolver");
    w.wire(solver, room.output, EffectPorts::Mask);
    const int bends = w.after(held, "simulation.deformerSolver", {{"substeps", 90.0F}, {"gusts", 0.0F}});
    w.wire(solver, bends, EffectPorts::Second);
    w.wire(bends, room.output, EffectPorts::Deformables);

    const int embers = w.node("simulation.particleEmitter", {{"shape", 1.0F}, {"positionY", 0.1F}, {"sizeX", 2.6F}, {"sizeY", 0.1F}, {"sizeZ", 2.0F}, {"rate", 260.0F}, {"most", 3000.0F}, {"life", 4.0F}, {"speed", 0.35F}, {"look", 2.0F}, {"sizeBirth", 0.012F},
                                                             {"sizeDeath", 0.006F}, {"emission", 14.0F}});
    w.colour(embers, "colorBirth", {1.0F, 0.55F, 0.18F});
    w.colour(embers, "colorDeath", {1.0F, 0.2F, 0.04F});
    w.wire(w.after(embers, "simulation.particleForce", {{"kind", 2.0F}, {"strength", 0.5F}, {"response", 2.0F}}), room.output);
    const int haze = w.node("simulation.volumeSource", {{"shape", 0.0F}, {"positionY", 0.25F}, {"sizeX", 3.0F}, {"sizeY", 0.5F}, {"sizeZ", 2.4F}, {"density", 0.6F}, {"temperature", 0.0F}, {"noise", 0.9F}});
    const int air = w.after(haze, "simulation.volumeSolver", {{"centreY", 0.8F}, {"sizeX", 3.4F}, {"sizeY", 1.6F}, {"sizeZ", 2.8F}, {"resolution", 0.0F}, {"buoyancy", 0.0F}, {"weight", 0.3F}, {"dissipation", 0.9F}, {"thickness", 0.8F}, {"fire", 0.0F}, {"expand", 0.0F}, {"push", 0.0F}});
    w.wire(solver, air, EffectPorts::Second);
    w.wire(air, room.output, EffectPorts::Second);
    w.leave();

    int posts = 0;
    for (const float x : {-1.0F, 1.0F}) {
        for (const float z : {-1.0F, 1.0F}) {
            const int post = mesh(w, MeshSourceKind::Cube, {x, 0.44F, z}, {0.05F, 0.88F, 0.05F}, {0.12F, 0.12F, 0.13F}, 0.3F);
            posts = posts == 0 ? post : both(w, posts, post);
        }
    }
    const int scene = seen(w, room, both(w, posts, ground(w, {0.09F, 0.085F, 0.08F}, 0.35F)));
    const auto area = [&](const Rgb& colour, float intensity, Vec3 at, float down, float round) {
        const int light = w.node("scene3d.light", {{"type", 4.0F}, {"intensity", intensity}, {"translateX", at.x}, {"translateY", at.y}, {"translateZ", at.z}, {"rotateX", down}, {"rotateY", round}});
        w.colour(light, "color", colour);
        return light;
    };
    const int view = camera(w, {1.5F, 1.75F, 4.1F}, -12.0F, 20.0F, 38.0F);
    return shoot(w, scene, view, {area({1.0F, 0.85F, 0.65F}, 5.0F, {-1.8F, 3.0F, 1.4F}, -55.0F, -50.0F), area({0.45F, 0.65F, 1.0F}, 3.0F, {2.2F, 2.2F, -1.6F}, -35.0F, 130.0F), sky(w, {0.12F, 0.15F, 0.22F}, {0.05F, 0.045F, 0.04F}, 0.6F)},
                 w.solid({0.02F, 0.024F, 0.032F}), {{"ambient", 0.0F}, {"engine", 1.0F}, {"pathSamples", 24.0F}, {"pathBounces", 6.0F}});
}

} // namespace

const std::vector<TemplateGraphs::Template>& TemplateGraphs::showcases() {
    static const std::vector<Template> list{
        {"showcase.wrecking", QT_TRANSLATE_NOOP("Templates", "Wrecking Ball"), QT_TRANSLATE_NOOP("Templates", "A ball on a simulated rope breaks a glued wall; splinters and dust: rope, rigid bodies, particles and smoke"), wreckingBall},
        {"showcase.blast", QT_TRANSLATE_NOOP("Templates", "Blast Front & Banners"), QT_TRANSLATE_NOOP("Templates", "Fire bursts a block, its shockwave throws crates and blows two banners: smoke, rigid bodies and cloth"), blastFront},
        {"showcase.storm", QT_TRANSLATE_NOOP("Templates", "Storm Cargo"), QT_TRANSLATE_NOOP("Templates", "Crates and floats fall into a swell, splash and drift: ocean, liquid, whitewater and rigid bodies"), stormCargo},
        {"showcase.sand", QT_TRANSLATE_NOOP("Templates", "Title in the Sand"), QT_TRANSLATE_NOOP("Templates", "Letters fall into sand, dust drifts off in a field: rigid bodies, sand, particles and smoke"), sandTitle},
        {"showcase.field", QT_TRANSLATE_NOOP("Templates", "One Field Drives All"), QT_TRANSLATE_NOOP("Templates", "One FieldExpression moves embers, smoke, ribbons and floating bodies; a, b and c change it"), oneField},
        {"showcase.soft", QT_TRANSLATE_NOOP("Templates", "Soft Landing"), QT_TRANSLATE_NOOP("Templates", "Jelly and a steel ball fall into a net, with embers and haze: path tracing"), softLanding}};
    return list;
}
