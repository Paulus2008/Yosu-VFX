// Water: a flood against obstacles, waves that break on a beach, shallow water under
// coloured lamps. Simulated at full size in the viewer as well.

#include "TemplateParts.h"

namespace {

using namespace TemplateParts;

struct Water {
    int container = 0;
    int output = 0;
    int geometry = 0; // what is wired into the container
};
Water enter(GraphWriter& w) {
    Water water;
    water.container = w.enter({{"end", 240.0F}, {"previewParticles", 0.0F}, {"previewVoxels", 0.0F}});
    water.output = w.node("simulation.output");
    water.geometry = w.node("simulation.input");
    return water;
}
// What the liquid flows round, and that it is seen: `solver` to the surface and the outputs.
int obstacles(GraphWriter& w, const Water& water, int liquid, float push = 1.0F) {
    const int collision = w.after(liquid, "simulation.liquidCollision", {{"push", push}});
    w.wire(water.geometry, collision, EffectPorts::Second);
    return collision;
}
void shown(GraphWriter& w, const Water& water, int solver, const GraphWriter::Rgb& colour, float depth, float foam) {
    const int surface = w.after(solver, "simulation.liquidSurface", {{"smoothing", 6.0F}, {"depth", depth}, {"foam", foam}, {"roughness", 0.01F}});
    w.colour(surface, "color", colour);
    w.wire(surface, water.output, EffectPorts::Liquid);
}
void foams(GraphWriter& w, const Water& water, int solver, float amount) {
    w.wire(w.after(solver, "simulation.whitewater", {{"amount", amount}, {"spray", 0.5F}, {"bubbles", 0.25F}, {"trapped", 3.0F}, {"slowest", 1.5F}, {"life", 1.6F}, {"sizeBirth", 0.006F}, {"sizeDeath", 0.002F}, {"opacity", 0.6F}}), water.output);
}
int ground(GraphWriter& w, const GraphWriter::Rgb& colour, float roughness) {
    const int floor = w.node("scene3d.mesh", {{"source", 2.0F}, {"translateY", -0.004F}, {"uniformScale", 60.0F}, {"roughness", roughness}});
    w.colour(floor, "color", colour);
    return floor;
}

// A wall of water is let go and hits a ball, a pillar and a block.
int collision(GraphWriter& w) {
    const int ball = w.node("scene3d.mesh", {{"source", 3.0F}, {"translateX", 0.45F}, {"translateY", 0.22F}, {"translateZ", 0.22F}, {"uniformScale", 0.44F}, {"roughness", 0.3F}});
    w.colour(ball, "color", {0.85F, 0.22F, 0.04F});
    const int pillar = w.node("scene3d.mesh", {{"source", 1.0F}, {"translateX", 0.2F}, {"translateY", 0.5F}, {"translateZ", -0.32F}, {"rotateY", 24.0F}, {"scaleX", 0.2F}, {"scaleY", 1.0F}, {"scaleZ", 0.2F},
                                               {"roughness", 0.6F}});
    w.colour(pillar, "color", {0.5F, 0.48F, 0.44F});
    const int block = w.node("scene3d.mesh", {{"source", 1.0F}, {"translateX", 1.0F}, {"translateY", 0.15F}, {"translateZ", -0.15F}, {"rotateY", -18.0F}, {"scaleX", 0.3F}, {"scaleY", 0.3F}, {"scaleZ", 0.4F},
                                              {"roughness", 0.6F}});
    w.colour(block, "color", {0.1F, 0.24F, 0.34F});
    const int things = both(w, both(w, ball, pillar), block);

    const Water water = enter(w);
    const int pool = w.node("simulation.liquidSource", {{"positionX", -1.05F}, {"positionY", 0.4F}, {"positionZ", 0.0F}, {"sizeX", 0.9F}, {"sizeY", 0.8F}, {"sizeZ", 1.2F}});
    const int solver = w.after(obstacles(w, water, pool), "simulation.liquidSolver", {{"centreY", 0.7F}, {"sizeX", 3.0F}, {"sizeY", 1.4F}, {"sizeZ", 1.2F}, {"separation", 0.0125F}});
    shown(w, water, solver, {0.3F, 0.68F, 0.78F}, 1.2F, 0.35F);
    foams(w, water, solver, 25.0F);
    w.leave();
    w.wire(things, water.container);

    const int scene = both(w, GraphWriter::output(water.container, SimulationOutput::Particles), both(w, things, ground(w, {0.05F, 0.055F, 0.065F}, 0.7F)));
    const int sun = w.node("scene3d.light", {{"intensity", 1.0F}, {"rotateX", -52.0F}, {"rotateY", 40.0F}});
    w.colour(sun, "color", {1.0F, 0.94F, 0.85F});
    const int camera = w.node("scene3d.camera", {{"translateX", 0.9F}, {"translateY", 1.75F}, {"translateZ", 3.9F}, {"rotateX", -19.0F}, {"rotateY", 12.0F}, {"focalLength", 36.0F}});
    return shoot(w, scene, camera, {sun, sky(w, {0.55F, 0.75F, 1.0F}, {0.12F, 0.13F, 0.15F}, 0.5F)}, w.solid({0.035F, 0.045F, 0.06F}), {{"ambient", 0.0F}});
}

// A paddle makes waves; they run up a beach and break.
int waves(GraphWriter& w) {
    // So thick that there is never room behind it.
    const int paddle = w.node("scene3d.mesh", {{"source", 1.0F}, {"translateX", -2.65F}, {"translateY", 0.45F}, {"scaleX", 0.9F}, {"scaleY", 1.0F}, {"scaleZ", 1.6F}, {"roughness", 0.5F}});
    w.colour(paddle, "color", {0.16F, 0.18F, 0.2F});
    w.drive(paddle, "translateX", QStringLiteral("value+0.17*(1-cos(time*3.2))"));
    const int beach = w.node("scene3d.mesh", {{"source", 1.0F}, {"translateX", 1.75F}, {"translateY", -0.05F}, {"rotateZ", 15.0F}, {"scaleX", 2.8F}, {"scaleY", 0.5F}, {"scaleZ", 1.6F}, {"roughness", 0.9F}});
    w.colour(beach, "color", {0.42F, 0.33F, 0.22F});
    const int things = both(w, paddle, beach);

    const Water water = enter(w);
    const int pool = w.node("simulation.liquidSource", {{"positionX", 0.15F}, {"positionY", 0.21F}, {"positionZ", 0.0F}, {"sizeX", 4.6F}, {"sizeY", 0.42F}, {"sizeZ", 1.5F}});
    const int solver = w.after(obstacles(w, water, pool), "simulation.liquidSolver", {{"centreY", 0.6F}, {"sizeX", 5.0F}, {"sizeY", 1.2F}, {"sizeZ", 1.5F}, {"separation", 0.014F}});
    shown(w, water, solver, {0.16F, 0.55F, 0.62F}, 1.0F, 0.6F);
    foams(w, water, solver, 30.0F);
    w.leave();
    w.wire(things, water.container);

    const int scene = both(w, GraphWriter::output(water.container, SimulationOutput::Particles), both(w, things, ground(w, {0.05F, 0.048F, 0.045F}, 0.9F)));
    const int sun = w.node("scene3d.light", {{"intensity", 1.1F}, {"rotateX", -34.0F}, {"rotateY", -40.0F}});
    w.colour(sun, "color", {1.0F, 0.82F, 0.62F});
    const int camera = w.node("scene3d.camera", {{"translateX", 1.3F}, {"translateY", 1.5F}, {"translateZ", 4.6F}, {"rotateX", -15.0F}, {"rotateY", 13.0F}, {"focalLength", 33.0F}});
    return shoot(w, scene, camera, {sun, sky(w, {0.6F, 0.72F, 0.9F}, {0.12F, 0.1F, 0.09F}, 0.6F)}, w.solid({0.09F, 0.1F, 0.12F}), {{"ambient", 0.0F}});
}

// Drops fall into shallow water on tiles; three coloured lamps draw caustics on them. The
// path tracer bends their light for real.
int shallow(GraphWriter& w) {
    std::vector<BezierShape> tiles;
    constexpr float Step = 1080.0F / 8.0F;
    for (int y = 0; y < 8; ++y) {
        for (int x = 0; x < 8; ++x) {
            tiles.push_back(w.roundedBox({(static_cast<float>(x) - 3.5F) * Step, (static_cast<float>(y) - 3.5F) * Step, Step - 7.0F, Step - 7.0F}, 9.0F));
        }
    }
    const int picture = w.over(w.solid({0.1F, 0.11F, 0.12F}), w.solid({0.5F, 0.56F, 0.58F}), w.shapes(std::move(tiles)));
    const int tiled = w.after(picture, "scene3d.card", {{"rotateX", -90.0F}, {"translateY", -0.002F}, {"uniformScale", 3.0F}, {"alphaMode", 0.0F}, {"shading", 0.0F}, {"roughness", 0.5F}, {"castShadows", 1.0F}});

    const Water water = enter(w);
    int liquid = w.node("simulation.liquidSource", {{"positionX", 0.0F}, {"positionY", 0.06F}, {"sizeX", 2.8F}, {"sizeY", 0.12F}, {"sizeZ", 2.0F}});
    constexpr float Drops[5][3] = {{-0.55F, 0.5F, 0.2F}, {0.6F, 0.8F, -0.25F}, {0.1F, 1.15F, 0.45F}, {-0.8F, 1.3F, -0.4F}, {0.85F, 1.42F, 0.3F}};
    for (const auto& drop : Drops) {
        liquid = w.after(liquid, "simulation.liquidSource", {{"shape", 1.0F}, {"positionX", drop[0]}, {"positionY", drop[1]}, {"positionZ", drop[2]}, {"sizeX", 0.11F}, {"sizeY", 0.11F}, {"sizeZ", 0.11F}});
    }
    const int breeze = w.after(liquid, "simulation.liquidForce", {{"kind", 2.0F}, {"strength", 0.25F}, {"response", 0.6F}, {"frequency", 1.6F}, {"evolution", 0.6F}});
    const int solver = w.after(breeze, "simulation.liquidSolver", {{"centreY", 0.75F}, {"sizeX", 2.8F}, {"sizeY", 1.5F}, {"sizeZ", 2.0F}, {"separation", 0.01F}, {"tension", 0.07F}});
    shown(w, water, solver, {0.4F, 0.8F, 0.85F}, 1.5F, 0.0F);
    w.leave();

    const auto lamp = [&](float x, float z, const GraphWriter::Rgb& colour, const char* way) {
        const int light = w.node("scene3d.light", {{"type", 1.0F}, {"intensity", 0.75F}, {"translateX", x}, {"translateY", 1.1F}, {"translateZ", z}, {"shadowSoftness", 0.02F}});
        w.colour(light, "color", colour);
        w.drive(light, "translateX", QLatin1String(way));
        return light;
    };
    const int warm = lamp(-0.9F, -0.5F, {1.0F, 0.5F, 0.16F}, "value+0.25*sin(time*0.7)");
    const int cold = lamp(0.9F, -0.4F, {0.16F, 0.5F, 1.0F}, "value+0.25*sin(time*0.6+2)");
    const int white = lamp(0.0F, 0.7F, {0.9F, 0.35F, 0.75F}, "value+0.3*sin(time*0.5+4)");
    const int scene = both(w, GraphWriter::output(water.container, SimulationOutput::Particles), tiled);
    const int camera = w.node("scene3d.camera", {{"translateX", 0.0F}, {"translateY", 1.45F}, {"translateZ", 2.2F}, {"rotateX", -36.0F}, {"focalLength", 35.0F}});
    return shoot(w, scene, camera, {warm, cold, white}, w.solid({0.01F, 0.012F, 0.016F}), {{"ambient", 0.05F}, {"engine", 1.0F}, {"pathSamples", 16.0F}, {"pathBounces", 8.0F}});
}

} // namespace

const std::vector<TemplateGraphs::Template>& TemplateGraphs::water() {
    static const std::vector<Template> list{
        {"water.collision", QT_TRANSLATE_NOOP("Templates", "Water Collision"), QT_TRANSLATE_NOOP("Templates", "A wall of water hits a ball, a pillar and a block: LiquidCollision, LiquidSolver and spray"), collision},
        {"water.waves", QT_TRANSLATE_NOOP("Templates", "Breaking Waves"), QT_TRANSLATE_NOOP("Templates", "A paddle makes waves that run up a beach and break; its expression sets their height and pace"), waves},
        {"water.shallow", QT_TRANSLATE_NOOP("Templates", "Shallow Water & Lights"),
         QT_TRANSLATE_NOOP("Templates", "Drops fall into shallow water, three colored lamps draw caustics on the tiles: path tracing"), shallow}};
    return list;
}
