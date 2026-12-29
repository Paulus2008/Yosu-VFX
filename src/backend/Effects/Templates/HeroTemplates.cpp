// Whole shots of nodes: simulations, tracked surfaces and deep pictures.

#include "TemplateParts.h"

#include "backend/Effects/Stack/EffectChain.h"

namespace {

using namespace TemplateParts;

float frameAt(const GraphWriter& w, double seconds) { return std::max(1.0F, static_cast<float>(std::lround(seconds * w.framesPerSecond()))); }

// A shaft of light through a slatted window, haze and dust in it.
int godRays(GraphWriter& w) {
    // The slats hang outside of the picture, between the lamp and the room.
    int slats = 0;
    for (int slat = 0; slat < 5; ++slat) {
        const int one = w.node("scene3d.mesh", {{"source", 1.0F}, {"translateX", -2.5F}, {"translateY", 2.05F + 0.42F * static_cast<float>(slat)}, {"translateZ", 0.0F}, {"rotateZ", 32.0F},
                                                {"scaleX", 0.05F}, {"scaleY", 0.2F}, {"scaleZ", 3.0F}});
        w.colour(one, "color", {0.02F, 0.02F, 0.02F});
        slats = slat == 0 ? one : both(w, slats, one);
    }

    const int room = w.enter({{"end", 100000.0F}, {"previewVoxels", 0.0F}});
    const int out = w.node("simulation.output");
    const int haze = w.node("simulation.volumeSource", {{"shape", 0.0F}, {"positionY", 1.1F}, {"sizeX", 4.2F}, {"sizeY", 2.2F}, {"sizeZ", 1.8F}, {"density", 0.55F}, {"temperature", 0.0F},
                                                        {"softness", 0.5F}, {"noise", 0.75F}});
    const int air = w.after(haze, "simulation.volumeSolver", {{"centreY", 1.25F}, {"sizeX", 5.0F}, {"sizeY", 2.5F}, {"sizeZ", 2.4F}, {"resolution", 0.0F}, {"dissipation", 0.5F},
                                                              {"buoyancy", 0.0F}, {"weight", 0.0F}, {"vorticity", 1.0F}, {"turbulence", 0.25F}, {"turbulenceFrequency", 1.2F}, {"windX", 0.08F},
                                                              {"thickness", 0.9F}, {"fire", 0.0F}, {"objectShadow", 0.0F}});
    w.colour(air, "smokeColor", {0.95F, 0.93F, 0.9F});
    w.wire(air, out, EffectPorts::Second);
    const int dust = w.node("simulation.particleEmitter", {{"shape", 1.0F}, {"positionY", 1.1F}, {"sizeX", 4.0F}, {"sizeY", 2.2F}, {"sizeZ", 1.6F}, {"rate", 260.0F}, {"most", 4000.0F}, {"life", 7.0F},
                                                           {"speed", 0.04F}, {"speedVariation", 1.0F}, {"spread", 180.0F}, {"look", 1.0F}, {"sizeBirth", 0.008F}, {"sizeDeath", 0.008F},
                                                           {"sizeVariation", 0.8F}, {"opacity", 0.75F}, {"fadeIn", 0.3F}});
    w.colour(dust, "colorBirth", {1.0F, 0.9F, 0.75F});
    w.colour(dust, "colorDeath", {1.0F, 0.9F, 0.75F});
    const int drift = w.after(dust, "simulation.particleForce", {{"kind", 2.0F}, {"strength", 0.12F}, {"response", 1.0F}, {"frequency", 0.8F}, {"evolution", 0.2F}});
    w.wire(drift, out);
    w.leave();

    const int beam = w.node("scene3d.light", {{"type", 2.0F}, {"intensity", 20.0F}, {"cone", 38.0F}, {"penumbra", 4.0F}, {"translateX", -5.2F}, {"translateY", 4.9F}, {"rotateX", -37.0F},
                                              {"rotateY", -90.0F}, {"shadowSoftness", 0.02F}});
    w.colour(beam, "color", {1.0F, 0.86F, 0.66F});
    const int camera = w.node("scene3d.camera", {{"translateY", 1.15F}, {"translateZ", 4.4F}, {"focalLength", 50.0F}});
    w.key(camera, "translateX", 0.0, -0.18F, KeyframeInterpolation::Linear);
    w.key(camera, "translateX", 8.0, 0.18F, KeyframeInterpolation::Linear);
    const int scene = both(w, both(w, GraphWriter::output(room, SimulationOutput::Volume), GraphWriter::output(room, SimulationOutput::Particles)), slats);
    const int dim = w.after(Picture, "color.correction", {{"exposure", -0.7F}, {"contrast", 1.08F}});
    const int render = shoot(w, scene, camera, {beam}, dim, {{"ambient", 0.02F}, {"resolutionScale", 0.5F}});
    return w.after(render, "stylize.glow", {{"threshold", 0.7F}, {"radius", w.pixels(60.0F)}, {"intensity", 0.18F}});
}

// A picture on the surface the Planar Tracker follows, the focus moves onto it.
int screenReplacement(GraphWriter& w) {
    // What the screen shows: a media node, and an interface over it.
    int screen = w.over(w.solid({0.012F, 0.022F, 0.035F}), w.node("composite.media", {{"fit", 1.0F}}));
    constexpr GraphWriter::Rgb Light{0.28F, 0.85F, 1.0F};
    const int colour = w.solid(Light, 0.9F);
    const float half = w.width() / 2.0F;
    const auto ring = [&](float x, float y, float size, float width) {
        return w.shapes({w.round({x, y, size, size}), w.round({x, y, size - 2.0F * width, size - 2.0F * width}, ShapeCombine::Subtract)});
    };
    const int rim = w.shapes({w.roundedBox({0.0F, 0.0F, w.width() - 60.0F, 1020.0F}, 26.0F), w.roundedBox({0.0F, 0.0F, w.width() - 72.0F, 1008.0F}, 21.0F, ShapeCombine::Subtract)});
    screen = w.over(screen, colour, rim);
    screen = w.over(screen, colour, ring(0.5F * half, 60.0F, 420.0F, 12.0F));
    const int needle = w.after(w.shapes({w.roundedBox({0.0F, -84.0F, 8.0F, 150.0F}, 4.0F)}), "mask.transform", {{"offsetX", w.pixels(0.5F * half)}, {"offsetY", w.pixels(60.0F)}, {"rotation", 1.0F}});
    w.drive(needle, "rotation", QStringLiteral("value*(75*sin(time*0.9)+18*sin(time*3.1))"));
    screen = w.over(screen, w.solid({1.0F, 0.45F, 0.12F}), needle);
    for (int bar = 0; bar < 6; ++bar) {
        const float length = 0.36F * w.width();
        const Box box{-0.48F * half, -90.0F + 74.0F * static_cast<float>(bar), length, 26.0F};
        const int mask = w.rectangle(box);
        openRight(w, mask, {box.x - 0.1F * length * static_cast<float>(bar % 3), box.y, length * (1.0F - 0.2F * static_cast<float>(bar % 3)), box.height}, 0.3 + 0.12 * bar, 1.3 + 0.12 * bar);
        screen = w.over(screen, colour, mask, {{"mix", 0.75F}});
    }
    screen = written(w, screen, tr("SYSTEM ONLINE"), 92.0F, -half + 90.0F, -340.0F, 0.2, {{"bold", 1.0F}, {"tracking", 0.05F}});
    w.colour(screen, "fill", {0.7F, 0.95F, 1.0F});
    screen = written(w, screen, QStringLiteral("{timecode}"), 54.0F, -half + 90.0F, -230.0F, 0.5);
    const int glow = w.after(screen, "stylize.glow", {{"threshold", 0.6F}, {"radius", w.pixels(40.0F)}, {"intensity", 0.4F}});

    const int tracker = w.after(Picture, "transform.planartracker");
    const int pinned = w.after(glow, "transform.cornerpin", {{"motionBlur", 1.0F}});
    w.wire(tracker, pinned, EffectPorts::Motion);
    // The room falls out of focus while the screen lights up; both stand at a depth of
    // their own until a depth picture is wired into them.
    const auto focused = [&](int picture, float depth, double seconds, float from, float to) {
        const int blur = w.after(picture, "blur.zdefocus", {{"convention", 2.0F}, {"near", 0.0F}, {"far", 10.0F}, {"size", 0.7F}, {"maximumBlur", w.pixels(26.0F)}, {"gain", 0.6F}});
        w.say(blur, QStringLiteral("rgba.R"));
        w.wire(w.solid({depth / 10.0F, depth / 10.0F, depth / 10.0F}), blur, EffectPorts::Second);
        w.key(blur, "focalPlane", 0.2, from);
        w.key(blur, "focalPlane", seconds, to);
        return blur;
    };
    const int back = focused(Picture, 6.0F, 1.6, 6.0F, 2.0F);
    return w.over(back, focused(pinned, 2.0F, 1.6, 6.0F, 2.0F));
}

// A block bursts: pieces, sparks and dust, fire and smoke.
int explosion(GraphWriter& w) {
    constexpr double Hit = 0.5;
    const int block = w.node("scene3d.mesh", {{"source", 1.0F}, {"translateY", 0.6F}, {"scaleX", 1.5F}, {"scaleY", 1.2F}, {"scaleZ", 0.7F}, {"roughness", 0.85F}});
    w.colour(block, "color", {0.34F, 0.32F, 0.3F});

    const int blast = w.enter({{"end", 240.0F}});
    const int out = w.node("simulation.output");
    const int geometry = w.node("simulation.input");
    const int body = w.node("simulation.rigidObject", {{"density", 2200.0F}, {"friction", 0.7F}, {"bounce", 0.15F}});
    w.wire(geometry, body, EffectPorts::Second);
    const int pieces = w.after(body, "simulation.voronoiFracture", {{"pieces", 180.0F}, {"clusters", 24.0F}, {"splinters", 0.25F}, {"own", 1.0F}, {"chunkImpulse", 150.0F}});
    w.colour(pieces, "insideColor", {0.5F, 0.46F, 0.4F});
    const int glue = w.after(pieces, "simulation.rigidConstraint", {{"breakImpulse", 120.0F}});
    const int charge = w.after(glue, "simulation.rigidForce", {{"kind", 6.0F}, {"strength", 5.5F}, {"positionY", 0.1F}, {"positionZ", 0.5F}, {"from", frameAt(w, Hit)}, {"frames", 2.0F}});
    const int solver = w.after(charge, "simulation.rigidSolver");
    w.wire(solver, out, EffectPorts::Mask);

    const int debris = w.after(solver, "simulation.rigidDebris", {{"amount", 60.0F}, {"most", 60000.0F}, {"life", 1.4F}, {"speed", 2.4F}, {"look", 2.0F}, {"sizeBirth", 0.012F}, {"sizeDeath", 0.004F},
                                                                  {"emission", 5.0F}, {"streak", 0.02F}});
    w.colour(debris, "colorBirth", {1.0F, 0.72F, 0.35F});
    w.colour(debris, "colorDeath", {0.8F, 0.12F, 0.02F});
    const int falling = w.after(debris, "simulation.particleForce");
    const int bouncing = w.after(falling, "simulation.particleCollision", {{"source", 1.0F}});
    w.wire(bouncing, out);

    const int charged = w.node("simulation.volumeSource", {{"positionY", 0.45F}, {"sizeX", 0.8F}, {"sizeY", 0.6F}, {"sizeZ", 0.6F}, {"density", 0.0F}, {"temperature", 0.0F}, {"noise", 0.6F}});
    for (const auto& [value, strength] : {std::pair("fuel", 42.0F), std::pair("temperature", 34.0F), std::pair("density", 14.0F)}) {
        w.key(charged, value, Hit - 0.05, 0.0F, KeyframeInterpolation::Hold);
        w.key(charged, value, Hit, strength, KeyframeInterpolation::Linear);
        w.key(charged, value, Hit + 0.22, 0.0F, KeyframeInterpolation::Hold);
    }
    const int trails = w.node("simulation.particleVolumeSource", {{"radius", 0.05F}, {"density", 10.0F}, {"temperature", 1.5F}, {"velocity", 0.4F}});
    w.wire(charged, trails);
    w.wire(bouncing, trails, EffectPorts::Second);
    const int fire = w.after(trails, "simulation.volumeSolver", {{"centreY", 1.6F}, {"sizeX", 4.0F}, {"sizeY", 3.2F}, {"sizeZ", 3.0F}, {"resolution", 1.0F}, {"dissipation", 0.35F}, {"cooling", 0.9F},
                                                                 {"buoyancy", 5.5F}, {"vorticity", 5.0F}, {"turbulence", 2.5F}, {"burn", 4.0F}, {"heat", 4.0F}, {"soot", 1.2F}, {"thickness", 14.0F},
                                                                 {"fire", 16.0F}, {"expand", 0.0F}});
    w.colour(fire, "smokeColor", {0.24F, 0.22F, 0.2F});
    w.wire(fire, out, EffectPorts::Second);
    w.leave();
    w.wire(block, blast);

    const int scene = both(w, GraphWriter::output(blast, SimulationOutput::Particles), GraphWriter::output(blast, SimulationOutput::Volume));
    const int sun = w.node("scene3d.light", {{"intensity", 1.0F}, {"rotateX", -42.0F}, {"rotateY", 38.0F}});
    const int flash = w.node("scene3d.light", {{"type", 1.0F}, {"translateY", 0.9F}, {"translateZ", 0.6F}, {"shadows", 0.0F}});
    w.colour(flash, "color", {1.0F, 0.55F, 0.2F});
    w.key(flash, "intensity", Hit - 0.05, 0.0F, KeyframeInterpolation::Hold);
    w.key(flash, "intensity", Hit, 14.0F);
    w.key(flash, "intensity", Hit + 1.2, 0.0F);
    const int camera = w.node("scene3d.camera", {{"translateX", 0.7F}, {"translateY", 1.2F}, {"translateZ", 5.4F}, {"rotateY", 6.0F}, {"rotateZ", 0.35F}});
    // The ground shakes when it goes off.
    w.drive(camera, "rotateZ", QStringLiteral("value*sin(time*47)*max(0,min(1,(time-0.5)*20))*exp(-3*max(0,time-0.5))"));
    const int render = shoot(w, scene, camera, {sun, flash}, Picture, {{"ambient", 0.05F}});
    return w.after(render, "stylize.glow", {{"threshold", 1.0F}, {"radius", w.pixels(70.0F)}, {"intensity", 0.35F}});
}

// Rows of houses at their distances, fog between them as deep samples: the camera
// drifts past and nothing needs a mask.
int foggyCity(GraphWriter& w) {
    const auto row = [&](float height, float shade, unsigned seed) {
        std::vector<BezierShape> houses;
        float x = -0.5F * w.width();
        while (x < 0.5F * w.width()) {
            seed = seed * 1664525U + 1013904223U;
            const float width = 90.0F + static_cast<float>(seed >> 24) * 0.55F;
            const float top = height * (0.55F + 0.45F * static_cast<float>((seed >> 16) & 255U) / 255.0F);
            houses.push_back(w.roundedBox({x + width / 2.0F, 540.0F - top / 2.0F, width - 8.0F, top}, 0.0F));
            x += width;
        }
        return w.over(w.solid({0.0F, 0.0F, 0.0F}, 0.0F), w.solid({shade, 1.05F * shade, 1.2F * shade}), w.shapes(std::move(houses)));
    };
    const auto card = [&](int picture, float distance, float widths) {
        // As wide as `widths` pictures at this distance (camera: 35 mm on 36 mm).
        const float size = widths * distance * 36.0F / 35.0F * 1080.0F / w.width();
        return w.after(picture, "scene3d.card", {{"translateZ", -distance}, {"uniformScale", size}, {"alphaMode", 1.0F}});
    };
    int planes = card(Picture, 60.0F, 1.12F);
    planes = both(w, planes, card(row(620.0F, 0.09F, 7U), 32.0F, 1.18F));
    planes = both(w, planes, card(row(470.0F, 0.05F, 21U), 17.0F, 1.3F));
    planes = both(w, planes, card(row(300.0F, 0.022F, 90U), 8.0F, 1.6F));
    const int camera = w.node("scene3d.camera", {{"translateY", 0.0F}});
    w.key(camera, "translateX", 0.0, -0.55F, KeyframeInterpolation::Linear);
    w.key(camera, "translateX", 8.0, 0.55F, KeyframeInterpolation::Linear);
    const int render = shoot(w, planes, camera, {}, w.solid({0.0F, 0.0F, 0.0F}, 0.0F), {{"headlight", 0.0F}});
    int deep = w.after(render, "deep.fromimage");
    // Fog banks: a colour, thicker towards the ground, over a stretch of the way.
    const auto bank = [&](float distance, float thickness, float density, const GraphWriter::Rgb& colour) {
        const int above = w.node("mask.gradient", {{"rotation", 180.0F}, {"centerY", 0.62F}, {"length", w.pixels(900.0F)}});
        const int fog = w.over(w.solid(colour, 0.35F * density), w.solid(colour, density), above);
        const int volume = w.after(fog, "deep.fromimage", {{"distance", 1.0F}, {"constant", distance}, {"thickness", thickness}});
        const int merge = w.after(deep, "deep.merge");
        w.wire(volume, merge, EffectPorts::Second);
        deep = merge;
    };
    bank(9.0F, 7.0F, 0.42F, {0.33F, 0.38F, 0.46F});
    bank(18.0F, 13.0F, 0.55F, {0.42F, 0.47F, 0.55F});
    bank(33.0F, 24.0F, 0.6F, {0.55F, 0.58F, 0.62F});
    const int flat = w.after(deep, "deep.toimage");
    const int blur = w.after(flat, "blur.zdefocus", {{"size", 0.35F}, {"maximumBlur", w.pixels(14.0F)}, {"depthOfField", 2.0F}});
    w.key(blur, "focalPlane", 0.0, 8.0F);
    w.key(blur, "focalPlane", 3.0, 20.0F);
    return blur;
}

} // namespace

// Letters of stone stand on the ground, then burst.
int TemplateGraphs::shatterTitle(GraphWriter& w) {
    constexpr double Hit = 1.6;
    const int text = w.node("scene3d.text", {{"size", 1.0F}, {"depth", 0.28F}, {"bold", 1.0F}, {"bevelWidth", 0.015F}, {"translateY", 0.55F}, {"roughness", 0.55F}, {"tracking", 0.04F}});
    w.say(text, tr("SHATTER"));
    w.colour(text, "color", {0.82F, 0.8F, 0.77F});
    const int blast = w.enter({{"end", 200.0F}});
    const int out = w.node("simulation.output");
    const int geometry = w.node("simulation.input");
    const int letters = w.node("simulation.rigidObject", {{"packed", 1.0F}, {"density", 1800.0F}, {"start", 1.0F}, {"friction", 0.6F}});
    w.wire(geometry, letters, EffectPorts::Second);
    const int pieces = w.after(letters, "simulation.voronoiFracture", {{"pieces", 42.0F}, {"own", 1.0F}});
    w.colour(pieces, "insideColor", {0.75F, 0.3F, 0.08F});
    const int glue = w.after(pieces, "simulation.rigidConstraint", {{"breakImpulse", 4.0F}});
    const int charge = w.after(glue, "simulation.rigidForce", {{"kind", 6.0F}, {"strength", 5.0F}, {"positionY", 0.3F}, {"positionZ", -0.8F}, {"from", frameAt(w, Hit)}});
    const int solver = w.after(charge, "simulation.rigidSolver");
    w.wire(solver, out, EffectPorts::Mask);
    const int dust = w.after(solver, "simulation.rigidDebris", {{"amount", 24.0F}, {"most", 40000.0F}, {"life", 0.9F}, {"sizeBirth", 0.012F}, {"sizeDeath", 0.03F}, {"opacity", 0.35F}});
    w.colour(dust, "colorBirth", {0.8F, 0.77F, 0.72F});
    w.colour(dust, "colorDeath", {0.6F, 0.58F, 0.55F});
    const int falling = w.after(dust, "simulation.particleForce", {{"strength", 3.0F}});
    w.wire(falling, out);
    // Every chip trails fine dust, which hangs in the light.
    const int trails = w.node("simulation.particleVolumeSource", {{"radius", 0.06F}, {"density", 1.1F}, {"temperature", 0.0F}, {"velocity", 0.5F}});
    w.wire(falling, trails, EffectPorts::Second);
    const int air = w.after(trails, "simulation.volumeSolver", {{"centreY", 1.2F}, {"sizeX", 7.0F}, {"sizeY", 2.8F}, {"sizeZ", 3.6F}, {"resolution", 0.0F}, {"dissipation", 1.1F}, {"buoyancy", 0.0F}, {"weight", 0.2F},
                                                                {"vorticity", 2.0F}, {"turbulence", 0.6F}, {"thickness", 2.0F}, {"fire", 0.0F}});
    w.colour(air, "smokeColor", {0.62F, 0.57F, 0.5F});
    w.wire(air, out, EffectPorts::Second);
    w.leave();
    w.wire(text, blast);
    const int sun = w.node("scene3d.light", {{"intensity", 0.9F}, {"rotateX", -40.0F}, {"rotateY", 35.0F}});
    const int rim = w.node("scene3d.light", {{"intensity", 1.4F}, {"rotateX", -20.0F}, {"rotateY", 160.0F}, {"shadows", 0.0F}});
    w.colour(rim, "color", {1.0F, 0.5F, 0.2F});
    const int camera = w.node("scene3d.camera", {{"translateY", 0.75F}, {"translateZ", 6.2F}});
    w.key(camera, "translateZ", 0.0, 6.6F, KeyframeInterpolation::Linear);
    w.key(camera, "translateZ", 5.0, 5.6F, KeyframeInterpolation::Linear);
    // The hit as the lens sees it.
    const int flash = w.node("scene3d.light", {{"type", 1.0F}, {"translateY", 0.8F}, {"translateZ", -0.9F}, {"shadows", 0.0F}});
    w.colour(flash, "color", {1.0F, 0.62F, 0.3F});
    w.key(flash, "intensity", Hit - 0.05, 0.0F, KeyframeInterpolation::Hold);
    w.key(flash, "intensity", Hit, 12.0F);
    w.key(flash, "intensity", Hit + 0.9, 0.0F);
    const int scene = both(w, GraphWriter::output(blast, SimulationOutput::Particles), GraphWriter::output(blast, SimulationOutput::Volume));
    const int render = shoot(w, scene, camera, {sun, rim, flash}, Picture, {{"ambient", 0.06F}});
    const int lens = w.after(render, "stylize.lensflare", {{"source", 2.0F}, {"intensity", 0.5F}, {"lens", 2.0F}, {"streak", 1.5F}, {"streakLook", 1.0F}, {"streakLength", 1.8F}, {"star", 0.4F}});
    w.wire(both(w, camera, flash), lens, EffectPorts::CameraDock);
    return w.after(lens, "blur.zdefocus", {{"focalPlane", 6.0F}, {"size", 0.5F}, {"maximumBlur", w.pixels(16.0F)}, {"depthOfField", 1.2F}});
}

const std::vector<TemplateGraphs::Template>& TemplateGraphs::heroShots() {
    static const std::vector<Template> list{
        {"hero.godrays", QT_TRANSLATE_NOOP("Templates", "Volumetric God-Rays & Dust"), QT_TRANSLATE_NOOP("Templates", "Light falls through slats into haze: VolumeSolver, particles and Render 3D"), godRays},
        {"hero.screen", QT_TRANSLATE_NOOP("Templates", "3D Screen Replacement & HUD"),
         QT_TRANSLATE_NOOP("Templates", "Set the corners of the Planar Tracker onto a screen and analyze it; a picture on the media node appears there"), screenReplacement, true},
        {"hero.explosion", QT_TRANSLATE_NOOP("Templates", "Explosive Debris & Pyro Impact"), QT_TRANSLATE_NOOP("Templates", "A block bursts into pieces, sparks, fire and smoke"), explosion},
        {"hero.fog", QT_TRANSLATE_NOOP("Templates", "Deep Foggy City Parallax"), QT_TRANSLATE_NOOP("Templates", "Rows of houses at their distances with fog between them, merged as deep samples"), foggyCity}};
    return list;
}
