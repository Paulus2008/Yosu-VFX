// Jobs 1 to 5: rigid bodies, smoke, fire and light.

#include "Film.h"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace production {

namespace {

using namespace TemplateParts;
// The ground bodies lie on, seen and lit.
int groundOf(GraphWriter& w, const GraphWriter::Rgb& colour, float size = 14.0F) {
    const int ground = w.node("scene3d.mesh", {{"source", 2.0F}, {"scaleX", size}, {"scaleZ", size}, {"roughness", 0.9F}});
    w.colour(ground, "color", colour);
    return ground;
}

} // namespace

// Metal letters stand still, then burst: glue, pieces, a blast and the dust of the
// cracks as smoke.
void shatterTitle() {
    Film film("1 RBD shatter title");
    const int hit = film.at(0.8);
    const auto graph = [&](bool blast) {
        GraphWriter w = film.writer();
        const int text = w.node("scene3d.text", {{"size", 1.1F}, {"depth", 0.3F}, {"bold", 1.0F}, {"bevelWidth", 0.02F}, {"translateY", 0.6F}, {"metallic", 1.0F}, {"roughness", 0.25F}});
        w.say(text, QStringLiteral("METAL"));
        w.colour(text, "color", {0.95F, 0.78F, 0.42F});
        const int room = w.enter({{"end", 200.0F}});
        const int out = w.node("simulation.output");
        const int geometry = w.node("simulation.input");
        const int letters = w.node("simulation.rigidObject", {{"packed", 1.0F}, {"density", 2700.0F}, {"start", 1.0F}});
        w.wire(geometry, letters, EffectPorts::Second);
        const int pieces = w.after(letters, "simulation.voronoiFracture", {{"pieces", 50.0F}, {"own", 1.0F}, {"insideMetallic", 1.0F}, {"insideRoughness", 0.6F}});
        const int glue = w.after(pieces, "simulation.rigidConstraint", {{"breakImpulse", 5.0F}});
        const int shock = w.after(glue, "simulation.rigidForce", {{"kind", 6.0F}, {"strength", blast ? 6.0F : 0.0F}, {"positionY", 0.3F}, {"positionZ", -0.8F}, {"from", static_cast<float>(hit)}});
        const int solver = w.after(shock, "simulation.rigidSolver");
        w.wire(solver, out, EffectPorts::Mask);
        const int debris = w.after(solver, "simulation.rigidDebris", {{"amount", 6.0F}, {"most", 40000.0F}, {"life", 0.7F}, {"sizeBirth", 0.012F}, {"sizeDeath", 0.02F}, {"opacity", 0.4F}});
        w.wire(debris, out);
        const int dust = w.node("simulation.particleVolumeSource", {{"radius", 0.05F}, {"density", 5.0F}, {"temperature", 0.4F}});
        w.wire(debris, dust, EffectPorts::Second);
        const int smoke = w.after(dust, "simulation.volumeSolver", {{"centreY", 1.2F}, {"sizeX", 5.0F}, {"sizeY", 2.4F}, {"sizeZ", 3.0F}, {"resolution", 0.0F}, {"buoyancy", 1.0F}, {"thickness", 3.0F}});
        w.wire(smoke, out, EffectPorts::Second);
        w.leave();
        w.wire(text, room);
        const int scene = both(w, both(w, GraphWriter::output(room, SimulationOutput::Particles), GraphWriter::output(room, SimulationOutput::Volume)), groundOf(w, {0.18F, 0.18F, 0.2F}));
        const int key = w.node("scene3d.light", {{"intensity", 1.2F}, {"rotateX", -40.0F}, {"rotateY", 30.0F}});
        const int rim = w.node("scene3d.light", {{"intensity", 0.8F}, {"rotateX", -20.0F}, {"rotateY", 160.0F}});
        const int camera = w.node("scene3d.camera", {{"translateY", 0.9F}, {"translateZ", 6.0F}});
        return w.take(shoot(w, scene, camera, {key, rim}, Picture, {{"ambient", 0.15F}}));
    };
    const QString plate = film.still("plate.png", gradient(film.size(), QColor(38, 44, 60), QColor(20, 20, 26)));
    constexpr int Length = 48;
    film.add(plate, 0, Length, graph(true));
    film.add(plate, Length, Length, graph(false)); // the same letters without the blast
    film.finish({}, true);

    const Change still = changed(film.frame(2), film.frame(hit - 2), 40);
    check(still.share < 0.003, QStringLiteral("1: glued letters stand still until the blast (%1)").arg(still.share));
    const Change whole = changed(film.frame(hit - 2), film.frame(Length + hit - 2), 40);
    check(whole.share < 0.003, QStringLiteral("1: before the blast both are the same (%1)").arg(whole.share));
    const Change burst = changed(film.frame(hit + 14), film.frame(Length + hit + 14), 40);
    const Rgb metal = mean(film.frame(5), QRect(502, 310, 16, 60)); // on the T
    std::printf("   burst: %.1f %% of the picture changed, %d px wide\n", 100.0 * burst.share, burst.box.width());
    check(burst.share > 0.08 && burst.box.width() > film.size().width() / 2, "1: the pieces and the dust fly apart");
    check(metal[0] > metal[2] + 15.0, QStringLiteral("1: letters of gold (%1 %2)").arg(metal[0]).arg(metal[2]));
}

// A heavy ball goes through a glued wall: splinters where it cracks, dust, and the
// shadow of the dust on the ground.
void collapsingWall() {
    Film film("2 collapsing wall");
    constexpr int Length = 54;
    const auto graph = [&](bool shadow) {
        GraphWriter w = film.writer();
        const int room = w.enter({{"end", 200.0F}});
        const int out = w.node("simulation.output");
        const int brick = w.node("scene3d.mesh", {{"source", 1.0F}, {"translateY", 0.9F}, {"scaleX", 0.25F}, {"scaleY", 1.8F}, {"scaleZ", 2.6F}, {"roughness", 0.95F}});
        w.colour(brick, "color", {0.55F, 0.28F, 0.2F});
        const int iron = w.node("scene3d.mesh", {{"source", 3.0F}, {"translateX", -2.6F}, {"translateY", 1.1F}, {"uniformScale", 0.7F}, {"metallic", 0.8F}, {"roughness", 0.4F}});
        w.colour(iron, "color", {0.25F, 0.26F, 0.28F});
        const int wall = w.node("simulation.rigidObject", {{"density", 1900.0F}, {"friction", 0.8F}});
        w.wire(brick, wall, EffectPorts::Second);
        const int cut = w.after(wall, "simulation.voronoiFracture", {{"pieces", 160.0F}, {"splinters", 0.3F}, {"own", 1.0F}});
        const int glue = w.after(cut, "simulation.rigidConstraint", {{"breakImpulse", 12.0F}, {"radius", 1.2F}});
        const int ball = w.after(glue, "simulation.rigidObject", {{"density", 7800.0F}, {"velocityX", 10.0F}, {"group", 2.0F}});
        w.wire(iron, ball, EffectPorts::Second);
        const int solver = w.after(ball, "simulation.rigidSolver");
        w.wire(solver, out, EffectPorts::Mask);
        const int cracks = w.after(solver, "simulation.rigidDebris", {{"amount", 30.0F}, {"most", 40000.0F}, {"life", 1.2F}, {"speed", 2.0F}, {"look", 0.0F}, {"sizeBirth", 0.015F}, {"sizeDeath", 0.01F}});
        const int falling = w.after(w.after(cracks, "simulation.particleForce"), "simulation.particleCollision", {{"source", 1.0F}});
        // Splinters of the splinters where they hit the ground.
        const int splinters = w.after(falling, "simulation.particleSpawn", {{"trigger", 2.0F}, {"amount", 3.0F}, {"most", 60000.0F}, {"life", 0.4F}, {"sizeBirth", 0.008F}});
        w.wire(splinters, out);
        const int dust = w.node("simulation.particleVolumeSource", {{"radius", 0.09F}, {"density", 18.0F}, {"temperature", 0.6F}});
        w.wire(falling, dust, EffectPorts::Second);
        const int smoke = w.after(dust, "simulation.volumeSolver", {{"centreX", 0.9F}, {"centreY", 1.6F}, {"sizeX", 7.0F}, {"sizeY", 3.2F}, {"sizeZ", 5.0F}, {"resolution", 1.0F}, {"buoyancy", 2.0F},
                                                                    {"thickness", 8.0F}, {"objectShadow", shadow ? 1.0F : 0.0F}, {"fire", 0.0F}});
        w.colour(smoke, "smokeColor", {0.62F, 0.55F, 0.48F});
        w.wire(smoke, out, EffectPorts::Second);
        w.leave();
        const int scene = both(w, both(w, GraphWriter::output(room, SimulationOutput::Particles), GraphWriter::output(room, SimulationOutput::Volume)), groundOf(w, {0.6F, 0.6F, 0.58F}, 20.0F));
        // Low from behind: the shadows fall towards the camera.
        const int sun = w.node("scene3d.light", {{"intensity", 1.3F}, {"rotateX", -45.0F}, {"rotateY", 215.0F}});
        const int camera = w.node("scene3d.camera", {{"translateX", -4.6F}, {"translateY", 2.6F}, {"translateZ", 6.6F}, {"rotateX", -13.0F}, {"rotateY", -36.0F}});
        return w.take(shoot(w, scene, camera, {sun}, Picture, {{"ambient", 0.12F}}));
    };
    const QString plate = film.still("plate.png", gradient(film.size(), QColor(120, 140, 170), QColor(170, 170, 165)));
    film.add(plate, 0, Length, graph(true));
    film.add(plate, Length, Length, graph(false));
    film.finish({}, true);

    const Change fall = changed(film.frame(3), film.frame(46), 60);
    check(fall.share > 0.1, QStringLiteral("2: the wall comes down (%1)").arg(fall.share));
    // Where the ground is still seen beside the dust, with and without its shadow.
    const auto shadowed = [&](int frame) {
        const QImage with = film.frame(frame);
        const QImage without = film.frame(Length + frame);
        int darker = 0;
        for (int y = 0; y < with.height(); ++y) {
            for (int x = 0; x < with.width(); ++x) {
                darker += qGray(with.pixel(x, y)) < qGray(without.pixel(x, y)) - 25 ? 1 : 0;
            }
        }
        return static_cast<double>(darker) / static_cast<double>(with.width() * with.height());
    };
    const double early = shadowed(30);
    const double late = shadowed(46);
    std::printf("   the dust shadows %.2f %% and %.2f %% of the picture\n", 100.0 * early, 100.0 * late);
    check(early > 0.004 && late > 0.004, "2: the dust shadows the ground");
    check(shadowed(3) < 1e-4, "2: no dust, no shadow");
}

// Fire, sparks that fly in its wind, and the air above it bends what is behind.
void explosion() {
    Film film("3 explosion and heat haze");
    constexpr int Length = 48;
    const auto graph = [&](bool haze) {
        GraphWriter w = film.writer();
        const int room = w.enter({{"end", 200.0F}});
        const int out = w.node("simulation.output");
        const int fuel = w.node("simulation.volumeSource", {{"positionY", 0.4F}, {"sizeX", 0.6F}, {"sizeY", 0.4F}, {"sizeZ", 0.6F}, {"density", 3.0F}, {"temperature", 18.0F}, {"fuel", 24.0F}, {"noise", 0.6F}});
        const int fire = w.after(fuel, "simulation.volumeSolver", {{"centreY", 1.5F}, {"sizeX", 2.6F}, {"sizeY", 3.0F}, {"sizeZ", 2.6F}, {"resolution", 0.0F}, {"cooling", 0.8F}, {"buoyancy", 5.0F},
                                                                   {"vorticity", 5.0F}, {"turbulence", 2.0F}, {"burn", 4.0F}, {"heat", 4.0F}, {"thickness", 8.0F}, {"fire", 0.6F}, {"fireTemperature", 1300.0F}});
        w.colour(fire, "smokeColor", {0.08F, 0.07F, 0.06F});
        w.wire(fire, out, EffectPorts::Second);
        const int sparks = w.node("simulation.particleEmitter", {{"shape", 1.0F}, {"positionY", 0.4F}, {"sizeX", 0.4F}, {"sizeY", 0.2F}, {"sizeZ", 0.4F}, {"rate", 1200.0F}, {"most", 8000.0F}, {"life", 1.4F},
                                                                 {"speed", 0.3F}, {"look", 2.0F}, {"sizeBirth", 0.014F}, {"sizeDeath", 0.004F}, {"emission", 6.0F}});
        w.colour(sparks, "colorBirth", {1.0F, 0.7F, 0.3F});
        const int carried = w.after(sparks, "simulation.volumeAdvect", {{"weight", 1.0F}, {"turbulence", 0.5F}});
        w.wire(fire, carried, EffectPorts::Second);
        w.wire(carried, out);
        w.leave();
        const int camera = w.node("scene3d.camera", {{"translateY", 1.35F}, {"translateZ", 4.6F}});
        const int nothing = w.solid({0.0F, 0.0F, 0.0F}, 0.0F);
        // How hot it is, seen by the same camera: the relief that bends the light.
        const int heat = w.after(shoot(w, GraphWriter::output(room, SimulationOutput::Volume), camera, {}, nothing), "transform.transform", {{"translateY", -0.09F}, {"edge", 1.0F}});
        const int bent = w.after(Picture, "transform.displace", {{"scaleX", haze ? 60.0F : 0.0F}, {"scaleY", haze ? 60.0F : 0.0F}, {"smooth", 10.0F}, {"limit", 40.0F}});
        w.wire(heat, bent, EffectPorts::Second);
        const int scene = both(w, GraphWriter::output(room, SimulationOutput::Volume), GraphWriter::output(room, SimulationOutput::Particles));
        return w.take(shoot(w, scene, camera, {}, bent));
    };
    const QString plate = film.still("wall.png", painted(film.size(), [](int x, int y) {
        return (x / 12 + y / 12) % 2 == 0 ? QColor(90, 96, 104) : QColor(46, 50, 58);
    }));
    film.add(plate, 0, Length, graph(true));
    film.add(plate, Length, Length, graph(false));
    film.finish({}, true);

    const int w = film.size().width();
    const int h = film.size().height();
    const Rgb core = mean(film.frame(40), QRect(w / 2 - 30, h * 2 / 3, 60, 60));
    std::printf("   the fire: %.0f %.0f %.0f\n", core[0], core[1], core[2]);
    check(core[0] > 180.0 && core[0] > core[2] + 25.0, "3: it burns, warm");
    // Beside and above the flames only the haze differs, far away nothing.
    const double bent = apart(film.frame(40), film.frame(Length + 40), QRect(w / 3, 0, w / 3, h / 2));
    const double far = apart(film.frame(40), film.frame(Length + 40), QRect(0, 0, w / 10, h));
    std::printf("   the wall behind the hot air moves by %.2f, beside it by %.2f\n", bent, far);
    check(bent > 1.0 && far < 0.3, "3: only hot air bends the picture");
    check(apart(film.frame(1), film.frame(Length + 1), QRect(0, 0, w, h / 3)) < 0.3, "3: before it burns nothing bends");
}

// Rounds at 60 m/s: a trail of smoke without holes and sparks off the ground.
void tracer() {
    Film film("4 tracer fire");
    constexpr int Length = 40;
    GraphWriter w = film.writer();
    const int room = w.enter({{"end", 200.0F}, {"substeps", 2.0F}});
    const int out = w.node("simulation.output");
    const int gun = w.node("simulation.particleEmitter", {{"positionX", -3.8F}, {"positionY", 1.9F}, {"rate", 8.0F}, {"most", 200.0F}, {"life", 1.0F}, {"lifeVariation", 0.0F}, {"speed", 60.0F}, {"speedVariation", 0.0F},
                                                          {"directionX", 1.0F}, {"directionY", -0.32F}, {"spread", 0.0F}, {"look", 2.0F}, {"sizeBirth", 0.03F}, {"sizeDeath", 0.03F}, {"emission", 20.0F}, {"streak", 0.02F}});
    const int hits = w.after(gun, "simulation.particleCollision", {{"source", 1.0F}, {"bounce", 0.35F}});
    const int struck = w.after(hits, "simulation.particleSpawn", {{"trigger", 2.0F}, {"amount", 60.0F}, {"most", 8000.0F}, {"life", 0.5F}, {"speed", 4.0F}, {"spread", 80.0F}, {"inherit", 0.06F}, {"look", 2.0F}, {"sizeBirth", 0.045F}, {"emission", 2.0F}, {"streak", 0.02F}});
    w.colour(struck, "colorBirth", {1.0F, 0.45F, 0.1F});
    w.wire(w.after(struck, "simulation.particleForce"), out);
    const int trail = w.node("simulation.particleVolumeSource", {{"radius", 0.05F}, {"density", 160.0F}, {"temperature", 0.0F}, {"velocity", 0.0F}});
    w.wire(hits, trail, EffectPorts::Second);
    const int smoke = w.after(trail, "simulation.volumeSolver", {{"centreY", 1.1F}, {"sizeX", 8.0F}, {"sizeY", 2.2F}, {"sizeZ", 1.2F}, {"resolution", 1.0F}, {"dissipation", 0.1F}, {"buoyancy", 0.0F}, {"weight", 0.0F},
                                                                 {"turbulence", 0.0F}, {"vorticity", 0.0F}, {"thickness", 14.0F}, {"fire", 0.0F}});
    w.wire(smoke, out, EffectPorts::Second);
    w.leave();
    const int scene = both(w, both(w, GraphWriter::output(room, SimulationOutput::Particles), GraphWriter::output(room, SimulationOutput::Volume)), groundOf(w, {0.1F, 0.1F, 0.11F}, 20.0F));
    const int sun = w.node("scene3d.light", {{"intensity", 3.0F}, {"rotateX", -50.0F}, {"rotateY", 20.0F}, {"shadows", 0.0F}});
    const int camera = w.node("scene3d.camera", {{"translateY", 1.2F}, {"translateZ", 7.6F}});
    const EffectStack graph = w.take(shoot(w, scene, camera, {sun}, Picture, {{"ambient", 0.2F}}));
    const QString plate = film.still("night.png", painted(film.size(), [](int, int) { return QColor(8, 9, 14); }));
    film.add(plate, 0, Length, graph);
    film.finish({}, true);

    // Along the way of the rounds, from the muzzle to the ground: every column has smoke.
    const QImage late = film.frame(36);
    const auto [width, height] = std::pair(film.size().width(), film.size().height());
    // Camera: 35 mm on 36 mm, 7.6 m away.
    const auto pixel = [&, w = width, h = height](double x, double y) {
        const double scale = w * 35.0 / 36.0 / 7.6;
        return QPointF(0.5 * w + x * scale, 0.5 * h - (y - 1.2) * scale);
    };
    double weakest = 1e9;
    for (double x = -3.2; x < 1.6; x += 0.05) {
        const QPointF p = pixel(x, 1.9 - 0.32 * (x + 3.8));
        weakest = std::min(weakest, luma(mean(late, QRect(static_cast<int>(p.x()) - 2, static_cast<int>(p.y()) - 5, 5, 11))));
    }
    const double air = luma(mean(late, QRect(width / 2 - 40, 10, 80, 30)));
    std::printf("   thinnest part of the trail %.1f, the air %.1f\n", weakest, air);
    check(weakest > air + 6.0, "4: the trail has no holes at 60 m/s");
    // Where they hit: sparks that were not there before the first round.
    const QPointF hit = pixel(2.1, 0.25);
    const QRect around(static_cast<int>(hit.x()) - 20, static_cast<int>(hit.y()) - 60, 220, 60);
    int sparks = 0; // more red than blue: neither smoke nor ground is
    for (int index = 6; index < Length; index += 2) {
        const QImage picture = film.frame(index);
        int warm = 0;
        for (int y = around.top(); y <= around.bottom(); ++y) {
            for (int x = around.left(); x <= around.right(); ++x) {
                warm += qRed(picture.pixel(x, y)) > qBlue(picture.pixel(x, y)) + 60 ? 1 : 0;
            }
        }
        sparks = std::max(sparks, warm);
    }
    std::printf("   %d pixels of sparks where the rounds hit\n", sparks);
    check(sparks > 40, "4: sparks where the rounds hit");
}

// A shaft of light in haze, dust in the shaft: smoke and particles in one pass.
void godRays() {
    Film film("5 god-rays and dust");
    constexpr int Length = 48;
    const auto graph = [&](float light, float haze) {
        GraphWriter w = film.writer();
        const int room = w.enter({{"end", 200.0F}});
        const int out = w.node("simulation.output");
        const int fog = w.node("simulation.volumeSource", {{"shape", 0.0F}, {"positionY", 1.2F}, {"sizeX", 4.4F}, {"sizeY", 2.3F}, {"sizeZ", 1.8F}, {"density", haze}, {"temperature", 0.0F}, {"softness", 0.4F}, {"noise", 0.4F}});
        const int air = w.after(fog, "simulation.volumeSolver", {{"centreY", 1.25F}, {"sizeX", 5.0F}, {"sizeY", 2.5F}, {"sizeZ", 2.4F}, {"resolution", 0.0F}, {"buoyancy", 0.0F}, {"weight", 0.0F}, {"dissipation", 0.4F},
                                                                 {"turbulence", 0.2F}, {"thickness", 0.9F}, {"fire", 0.0F}, {"windX", 0.05F}});
        w.wire(air, out, EffectPorts::Second);
        const int dust = w.node("simulation.particleEmitter", {{"shape", 1.0F}, {"positionY", 1.2F}, {"sizeX", 4.0F}, {"sizeY", 2.2F}, {"sizeZ", 1.6F}, {"rate", 700.0F}, {"most", 6000.0F}, {"life", 6.0F}, {"speed", 0.05F},
                                                               {"spread", 180.0F}, {"look", 0.0F}, {"sizeBirth", 0.012F}, {"sizeDeath", 0.012F}, {"opacity", 1.0F}});
        w.colour(dust, "colorBirth", {0.9F, 0.85F, 0.75F}); // solid grains: only where light falls on them they show
        w.colour(dust, "colorDeath", {0.9F, 0.85F, 0.75F});
        w.wire(w.after(dust, "simulation.particleForce", {{"kind", 2.0F}, {"strength", 0.15F}, {"response", 1.0F}}), out);
        w.leave();
        const int spot = w.node("scene3d.light", {{"type", 2.0F}, {"intensity", light}, {"cone", 16.0F}, {"penumbra", 3.0F}, {"translateX", -3.6F}, {"translateY", 4.4F}, {"rotateX", -42.0F}, {"rotateY", -90.0F}});
        const int camera = w.node("scene3d.camera", {{"translateY", 1.2F}, {"translateZ", 4.8F}});
        // One deep picture: smoke and dust sorted by their depth, then flat.
        const int scene = both(w, GraphWriter::output(room, SimulationOutput::Volume), GraphWriter::output(room, SimulationOutput::Particles));
        const int render = shoot(w, scene, camera, {spot}, w.solid({0.0F, 0.0F, 0.0F}, 0.0F), {{"ambient", 0.02F}});
        const int flat = w.after(w.after(render, "deep.fromimage"), "deep.toimage");
        return w.take(w.over(Picture, flat));
    };
    const QString plate = film.still("room.png", gradient(film.size(), QColor(14, 15, 20), QColor(22, 20, 18)));
    film.add(plate, 0, Length, graph(24.0F, 0.9F));
    film.add(plate, Length, Length, graph(0.0F, 0.9F));
    film.finish({}, true);

    // The spot comes from the upper left: its shaft crosses the middle.
    const QSize size = film.size();
    const auto lit = [&](int index, double x, double y) { return luma(mean(film.frame(index), QRect(static_cast<int>(x * size.width()) - 15, static_cast<int>(y * size.height()) - 15, 30, 30))); };
    const double shaft = lit(40, 0.5, 0.5);
    const double beside = lit(40, 0.8, 0.2);
    std::printf("   in the shaft %.1f, beside it %.1f, without the lamp %.1f\n", shaft, beside, lit(Length + 40, 0.5, 0.5));
    check(shaft > beside + 15.0 && shaft > lit(Length + 40, 0.5, 0.5) + 15.0, "5: the light stands in the haze");
    check(changed(film.frame(36), film.frame(44), 18).share > 0.001, "5: haze and dust drift");
}

} // namespace production
