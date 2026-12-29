// Science fiction and the big reveal: titles in space with the light of a real lens, a
// hologram, the opening of the studio.

#include "TemplateParts.h"

#include "backend/Effects/Stack/EffectChain.h"

#include <cmath>

namespace {

using namespace TemplateParts;
using Rgb = GraphWriter::Rgb;
constexpr auto Linear = KeyframeInterpolation::Linear;

// What metal mirrors: dark, with long lamps.
int studio(GraphWriter& w, const Rgb& cold, const Rgb& warm, float intensity) {
    int around = w.solid({0.03F, 0.035F, 0.05F});
    around = w.over(around, w.solid({0.34F, 0.35F, 0.38F}), w.rectangle({0.0F, -90.0F, 1.1F * w.width(), 170.0F}, {{"feather", std::min(w.pixels(240.0F), 500.0F)}}));
    const auto lamp = [&](const Box& box, const Rgb& colour, float feather) { around = w.over(around, w.solid(colour), w.rectangle(box, {{"feather", w.pixels(feather)}})); };
    lamp({0.0F, -300.0F, 0.96F * w.width(), 90.0F}, {1.0F, 1.0F, 1.0F}, 50.0F);
    lamp({-0.32F * w.width(), 20.0F, 0.07F * w.width(), 700.0F}, cold, 60.0F);
    lamp({0.3F * w.width(), 40.0F, 0.07F * w.width(), 640.0F}, warm, 60.0F);
    lamp({0.0F, 130.0F, 0.7F * w.width(), 26.0F}, cold, 30.0F);
    // Without shadows: their noise is a pattern on polished metal.
    return w.after(around, "scene3d.light", {{"type", 3.0F}, {"intensity", intensity}, {"environmentShadows", 0.0F}});
}
int metalText(GraphWriter& w, const QString& words, float size, const Rgb& face, const Rgb& bevel, float roughness) {
    const int text = w.node("scene3d.text", {{"size", size}, {"depth", 0.3F * size}, {"bevelWidth", 0.028F * size}, {"bold", 1.0F}, {"tracking", 0.06F}, {"metallic", 1.0F}, {"roughness", roughness},
                                             {"bevelOwn", 1.0F}, {"bevelMetallic", 1.0F}, {"bevelRoughness", 0.08F}, {"sidesOwn", 1.0F}, {"sidesMetallic", 1.0F}, {"sidesRoughness", 0.35F}});
    w.say(text, words);
    w.colour(text, "color", face);
    w.colour(text, "bevelColor", bevel);
    w.colour(text, "sidesColor", {0.3F * face[0], 0.3F * face[1], 0.34F * face[2]});
    return text;
}
struct Air {
    Vec3 middle, size;
    float density;
    float dust; // particles a second
};
// Haze that light and shadow become visible in, and dust adrift in it.
int haze(GraphWriter& w, const Air& air) {
    const int room = w.enter({{"end", 100000.0F}, {"previewVoxels", 0.0F}});
    const int out = w.node("simulation.output");
    const int source = w.node("simulation.volumeSource", {{"shape", 0.0F}, {"positionX", air.middle.x}, {"positionY", air.middle.y}, {"positionZ", air.middle.z}, {"sizeX", 0.86F * air.size.x}, {"sizeY", 0.86F * air.size.y},
                                                          {"sizeZ", 0.86F * air.size.z}, {"density", air.density}, {"temperature", 0.0F}, {"softness", 0.5F}, {"noise", 0.8F}});
    const int solver = w.after(source, "simulation.volumeSolver", {{"centreX", air.middle.x}, {"centreY", air.middle.y}, {"centreZ", air.middle.z}, {"sizeX", air.size.x}, {"sizeY", air.size.y}, {"sizeZ", air.size.z},
                                                                  {"resolution", 0.0F}, {"dissipation", 0.5F}, {"buoyancy", 0.0F}, {"weight", 0.0F}, {"vorticity", 1.0F}, {"turbulence", 0.3F}, {"turbulenceFrequency", 0.9F},
                                                                  {"windX", 0.1F}, {"thickness", 0.8F}, {"fire", 0.0F}});
    w.wire(solver, out, EffectPorts::Second);
    const int dust = w.node("simulation.particleEmitter", {{"shape", 1.0F}, {"positionX", air.middle.x}, {"positionY", air.middle.y}, {"positionZ", air.middle.z}, {"sizeX", air.size.x}, {"sizeY", air.size.y}, {"sizeZ", air.size.z},
                                                           {"rate", air.dust}, {"most", 8000.0F}, {"life", 6.0F}, {"speed", 0.05F}, {"speedVariation", 1.0F}, {"spread", 180.0F}, {"look", 1.0F}, {"sizeBirth", 0.012F},
                                                           {"sizeDeath", 0.012F}, {"sizeVariation", 0.8F}, {"opacity", 0.7F}, {"fadeIn", 0.3F}});
    w.wire(w.after(dust, "simulation.particleForce", {{"kind", 2.0F}, {"strength", 0.15F}, {"response", 1.0F}, {"frequency", 0.7F}, {"evolution", 0.2F}}), out);
    w.leave();
    return both(w, GraphWriter::output(room, SimulationOutput::Volume), GraphWriter::output(room, SimulationOutput::Particles));
}
int movingLamp(GraphWriter& w, const Rgb& colour, float intensity, float height, float z, double from, double to, float left, float right) {
    const int lamp = w.node("scene3d.light", {{"type", 1.0F}, {"intensity", intensity}, {"translateY", height}, {"translateZ", z}, {"shadows", 0.0F}});
    w.colour(lamp, "color", colour);
    w.key(lamp, "translateX", from, left);
    w.key(lamp, "translateX", to, right);
    return lamp;
}
// The flare of `lights` as `camera` sees them.
int flare(GraphWriter& w, int picture, int camera, std::initializer_list<int> lights, GraphWriter::Values values) {
    int scene = camera;
    for (const int light : lights) {
        scene = both(w, scene, light);
    }
    const int node = w.after(picture, "stylize.lensflare", values);
    w.set(node, "source", 2.0F);
    w.wire(scene, node, EffectPorts::CameraDock);
    return node;
}

// Dark metal turns out of the black while a light passes behind it.
int heroReveal(GraphWriter& w) {
    const int text = metalText(w, tr("HORIZON"), 1.0F, {0.56F, 0.6F, 0.66F}, {0.85F, 0.9F, 1.0F}, 0.24F);
    w.key(text, "rotateY", 0.0, -34.0F);
    w.key(text, "rotateY", 3.2, -5.0F);
    w.key(text, "rotateY", 8.0, 6.0F, Linear);
    const int lamp = movingLamp(w, {0.45F, 0.68F, 1.0F}, 7.0F, 0.52F, -2.4F, 0.2, 5.0, -5.2F, 4.4F);
    const int rim = w.node("scene3d.light", {{"intensity", 0.8F}, {"rotateX", -24.0F}, {"rotateY", 158.0F}, {"shadows", 0.0F}});
    w.colour(rim, "color", {1.0F, 0.6F, 0.32F});
    const int scene = both(w, text, haze(w, {{0.0F, 0.3F, -1.6F}, {11.0F, 3.4F, 3.0F}, 0.09F, 320.0F}));
    const int camera = w.node("scene3d.camera", {{"translateY", 0.3F}, {"focalLength", 45.0F}});
    w.key(camera, "translateZ", 0.0, 8.6F);
    w.key(camera, "translateZ", 6.0, 6.2F);
    const int render = shoot(w, scene, camera, {studio(w, {0.35F, 0.6F, 1.0F}, {1.0F, 0.55F, 0.25F}, 2.0F), lamp, rim}, w.solid({0.004F, 0.006F, 0.012F}), {{"ambient", 0.0F}});
    const int blur = w.after(render, "blur.zdefocus", {{"size", 0.45F}, {"maximumBlur", w.pixels(18.0F)}, {"depthOfField", 0.6F}});
    w.key(blur, "focalPlane", 0.0, 4.4F);
    w.key(blur, "focalPlane", 2.4, 7.0F);
    w.key(blur, "focalPlane", 6.0, 6.1F, Linear);
    const int lens = flare(w, blur, camera, {lamp}, {{"intensity", 0.7F}, {"lens", 2.0F}, {"ghosts", 0.8F}, {"streak", 1.6F}, {"streakLength", 1.8F}, {"star", 0.25F}, {"halo", 0.15F}, {"dirt", 0.35F}});
    const int fringe = w.after(lens, "stylize.aberration", {{"amount", 0.0016F}});
    return w.after(w.after(fringe, "stylize.filmGrain", {{"amount", 0.05F}, {"size", grain(w, 1.4F)}}), "stylize.vignette", {{"amount", 0.35F}, {"start", 0.6F}, {"softness", 0.9F}});
}

// A name and rings of light stand in the shot; a camera that was tracked holds them there.
int hologram(GraphWriter& w) {
    constexpr Rgb Light{0.1F, 0.62F, 0.9F};
    const int text = w.node("scene3d.text", {{"size", 0.5F}, {"depth", 0.04F}, {"bold", 1.0F}, {"tracking", 0.08F}, {"translateY", 0.2F}, {"roughness", 1.0F}, {"castShadows", 0.0F}});
    w.say(text, tr("TARGET 07"));
    w.colour(text, "color", {0.0F, 0.02F, 0.03F});
    w.colour(text, "emission", {1.2F * Light[0], 1.2F * Light[1], 1.2F * Light[2]});
    w.key(text, "uniformScale", 0.2, 0.0001F);
    w.key(text, "uniformScale", 0.7, 1.0F);
    // Rings drawn flat, laid into the room one above the other.
    const auto ring = [&](float size, float width, int gaps) {
        std::vector<BezierShape> shapes{w.round({0.0F, 0.0F, size, size}), w.round({0.0F, 0.0F, size - 2.0F * width, size - 2.0F * width}, ShapeCombine::Subtract)};
        for (int i = 0; i < gaps; ++i) {
            const float turn = 6.2831853F * static_cast<float>(i) / static_cast<float>(gaps);
            shapes.push_back(w.roundedBox({0.5F * size * std::cos(turn), 0.5F * size * std::sin(turn), 46.0F, 46.0F}, 0.0F, ShapeCombine::Subtract));
        }
        return w.over(w.solid({0.0F, 0.0F, 0.0F}, 0.0F), w.solid(Light, 0.85F), w.shapes(std::move(shapes)));
    };
    int scene = text;
    const struct {
        int picture;
        float height, size, pace;
    } rings[] = {{ring(980.0F, 14.0F, 6), -0.55F, 2.6F, 24.0F}, {ring(760.0F, 6.0F, 14), -0.42F, 2.6F, -38.0F}, {ring(980.0F, 4.0F, 3), 0.95F, 2.2F, 52.0F}};
    for (const auto& each : rings) {
        const int card = w.after(each.picture, "scene3d.card", {{"rotateX", -90.0F}, {"rotateY", each.pace}, {"translateY", each.height}, {"uniformScale", each.size}, {"alphaMode", 2.0F}, {"culling", 2.0F}, {"roughness", 1.0F}});
        w.drive(card, "rotateY", QStringLiteral("value*time"));
        scene = both(w, scene, card);
    }
    const int camera = w.node("scene3d.camera", {{"translateY", 0.75F}, {"translateZ", 4.6F}, {"rotateX", -8.0F}, {"focalLength", 35.0F}});
    w.wire(w.after(Picture, "scene3d.cameraTracker"), camera, EffectPorts::Motion); // analyse it: the camera follows
    int light = shoot(w, scene, camera, {}, w.solid({0.0F, 0.0F, 0.0F}, 0.0F), {{"headlight", 0.0F}, {"ambient", 1.0F}});
    // Lines run through it.
    std::vector<BezierShape> rows;
    for (int row = 0; row < 90; ++row) {
        rows.push_back(w.roundedBox({0.0F, -534.0F + 12.0F * static_cast<float>(row), 1.2F * w.width(), 7.0F}, 0.0F));
    }
    const int lines = w.after(w.shapes(std::move(rows), {{"feather", w.pixels(1.5F)}}), "mask.transform", {{"offsetY", w.pixels(12.0F)}});
    w.drive(lines, "offsetY", QStringLiteral("value*(time*1.5-floor(time*1.5))"));
    light = w.over(w.after(light, "color.correction", {{"exposure", -1.6F}}), light, lines, {{"mode", 0.0F}});
    const int split = w.after(light, "stylize.aberration", {{"amount", 0.004F}});
    w.drive(split, "amount", QStringLiteral("value*(1+2.5*exp(0-9*(time*0.7-floor(time*0.7))))"));
    const int flicker = w.after(split, "color.correction", {{"exposure", 0.0F}});
    w.drive(flicker, "exposure", QStringLiteral("value+0.12*sin(time*41)+0.08*sin(time*67+1)"));
    const int glow = w.after(flicker, "stylize.glow", {{"threshold", 0.15F}, {"radius", w.pixels(46.0F)}, {"intensity", 0.9F}});
    w.colour(glow, "tint", {0.4F, 0.85F, 1.2F});
    const int shot = w.after(Picture, "color.correction", {{"exposure", -0.35F}});
    return w.over(shot, glow, EffectStack::Unconnected, {{"mode", static_cast<float>(static_cast<int>(MergeMode::Screen))}});
}

} // namespace

// The opening: a beam cuts through the haze and finds the name, sparks spray from the
// letters, the lens answers, the camera comes to rest.
int TemplateGraphs::studioIntro(GraphWriter& w) {
    const int name = metalText(w, QStringLiteral("YOSU"), 1.15F, {1.0F, 0.72F, 0.36F}, {1.0F, 0.9F, 0.68F}, 0.2F);
    w.set(name, "translateY", 1.0F);
    w.key(name, "rotateY", 0.0, -58.0F);
    w.key(name, "rotateY", 3.4, -4.0F);
    w.key(name, "rotateY", 10.0, 4.0F, Linear);
    const int suffix = metalText(w, QStringLiteral("VFX  STUDIO"), 0.3F, {0.62F, 0.68F, 0.76F}, {0.9F, 0.95F, 1.0F}, 0.28F);
    w.set(suffix, "translateY", 0.36F);
    w.key(suffix, "uniformScale", 2.8, 0.0001F);
    w.key(suffix, "uniformScale", 4.0, 1.0F);
    const int floor = w.node("scene3d.mesh", {{"source", 2.0F}, {"scaleX", 40.0F}, {"scaleZ", 40.0F}, {"metallic", 0.0F}, {"roughness", 0.75F}});
    w.colour(floor, "color", {0.01F, 0.011F, 0.014F});

    const int show = w.enter({{"end", 100000.0F}, {"previewVoxels", 1.0F}});
    const int out = w.node("simulation.output");
    const int fog = w.node("simulation.volumeSource", {{"shape", 0.0F}, {"positionY", 1.3F}, {"positionZ", -1.0F}, {"sizeX", 9.0F}, {"sizeY", 2.5F}, {"sizeZ", 3.4F}, {"density", 0.1F}, {"temperature", 0.0F}, {"softness", 0.5F}, {"noise", 0.8F}});
    const int air = w.after(fog, "simulation.volumeSolver", {{"centreY", 1.5F}, {"centreZ", -1.0F}, {"sizeX", 10.5F}, {"sizeY", 3.0F}, {"sizeZ", 4.2F}, {"resolution", 0.0F}, {"dissipation", 0.5F}, {"buoyancy", 0.0F}, {"weight", 0.0F},
                                                             {"vorticity", 1.0F}, {"turbulence", 0.3F}, {"turbulenceFrequency", 0.9F}, {"windX", 0.12F}, {"thickness", 0.85F}, {"fire", 0.0F}});
    w.wire(air, out, EffectPorts::Second);
    const int sparks = w.node("simulation.particleEmitter", {{"shape", 1.0F}, {"positionY", 0.95F}, {"positionZ", 0.1F}, {"sizeX", 3.4F}, {"sizeY", 0.7F}, {"sizeZ", 0.2F}, {"rate", 0.0F}, {"most", 12000.0F}, {"life", 1.7F}, {"speed", 2.4F},
                                                             {"speedVariation", 0.8F}, {"spread", 75.0F}, {"look", 2.0F}, {"sizeBirth", 0.016F}, {"sizeDeath", 0.004F}, {"emission", 9.0F}, {"streak", 0.02F}});
    w.colour(sparks, "colorBirth", {1.0F, 0.72F, 0.34F});
    w.colour(sparks, "colorDeath", {0.9F, 0.16F, 0.03F});
    for (const auto& [at, rate] : {std::pair(0.0, 0.0F), std::pair(3.3, 0.0F), std::pair(3.45, 5200.0F), std::pair(4.1, 700.0F), std::pair(7.0, 60.0F)}) {
        w.key(sparks, "rate", at, rate, Linear);
    }
    const int fall = w.after(w.after(sparks, "simulation.particleForce"), "simulation.particleCollision", {{"source", 1.0F}});
    w.wire(fall, out);
    w.leave();

    const int beam = w.node("scene3d.light", {{"type", 2.0F}, {"intensity", 110.0F}, {"cone", 20.0F}, {"penumbra", 6.0F}, {"translateX", -4.8F}, {"translateY", 5.2F}, {"translateZ", -3.4F}, {"rotateX", -40.0F}, {"rotateY", -125.0F}, {"shadowFilter", 1.0F}});
    w.colour(beam, "color", {0.62F, 0.78F, 1.0F});
    w.key(beam, "rotateY", 0.0, -176.0F);
    w.key(beam, "rotateY", 3.2, -125.0F);
    const int passing = movingLamp(w, {1.0F, 0.66F, 0.34F}, 6.0F, 1.5F, -2.6F, 0.8, 5.6, -4.6F, 3.4F);
    const int scene = both(w, both(w, both(w, name, suffix), floor), both(w, GraphWriter::output(show, SimulationOutput::Volume), GraphWriter::output(show, SimulationOutput::Particles)));
    const int camera = w.node("scene3d.camera", {{"focalLength", 38.0F}});
    const auto fly = [&](double at, Vec3 to, float round, float up, KeyframeInterpolation way) {
        w.key(camera, "translateX", at, to.x, way);
        w.key(camera, "translateY", at, to.y, way);
        w.key(camera, "translateZ", at, to.z, way);
        w.key(camera, "rotateY", at, round, way);
        w.key(camera, "rotateX", at, up, way);
    };
    fly(0.0, {2.6F, 0.3F, 3.4F}, 34.0F, 9.0F, KeyframeInterpolation::EaseInOut);
    fly(4.0, {0.0F, 0.85F, 6.6F}, 0.0F, 1.0F, KeyframeInterpolation::EaseInOut);
    fly(10.0, {0.0F, 0.9F, 5.9F}, 0.0F, 0.0F, Linear);
    const int render = shoot(w, scene, camera, {studio(w, {0.3F, 0.55F, 1.0F}, {1.0F, 0.56F, 0.24F}, 2.4F), beam, passing}, w.solid({0.003F, 0.004F, 0.008F}), {{"ambient", 0.0F}});
    const int blur = w.after(render, "blur.zdefocus", {{"size", 0.6F}, {"maximumBlur", w.pixels(24.0F)}, {"depthOfField", 0.35F}});
    w.key(blur, "focalPlane", 0.0, 2.6F);
    w.key(blur, "focalPlane", 4.0, 6.5F);
    w.key(blur, "focalPlane", 10.0, 5.8F, Linear);
    const int lens = flare(w, blur, camera, {passing}, {{"intensity", 0.75F}, {"lens", 2.0F}, {"ghosts", 0.9F}, {"streak", 1.7F}, {"streakLength", 2.0F}, {"star", 0.3F}, {"halo", 0.2F}, {"dirt", 0.4F}});
    const int glow = w.after(lens, "stylize.glow", {{"threshold", 1.0F}, {"radius", w.pixels(40.0F)}, {"intensity", 0.45F}});
    const int dark = w.after(glow, "color.correction", {{"exposure", -5.0F}});
    w.key(dark, "exposure", 0.0, -5.0F);
    w.key(dark, "exposure", 1.0, 0.0F);
    const int film = w.after(dark, "stylize.filmGrain", {{"amount", 0.04F}, {"size", grain(w, 1.4F)}});
    return w.after(film, "stylize.vignette", {{"amount", 0.35F}, {"start", 0.6F}, {"softness", 0.9F}});
}

const std::vector<TemplateGraphs::Template>& TemplateGraphs::sciFi() {
    static const std::vector<Template> list{
        {"scifi.reveal", QT_TRANSLATE_NOOP("Templates", "Anamorphic Hero Reveal"),
         QT_TRANSLATE_NOOP("Templates", "Metal letters turn out of the dark, a light passes behind them: haze, lens flare, focus pull. Sound: Deep Braam"), heroReveal, false, true},
        {"scifi.hologram", QT_TRANSLATE_NOOP("Templates", "Hologram Projection & HUD"),
         QT_TRANSLATE_NOOP("Templates", "Text and rings of light stand in the shot; analyze the Camera Tracker inside and they stay there. Sound: Hologram On"), hologram},
        {"scifi.studio", QT_TRANSLATE_NOOP("Templates", "Studio Opening"),
         QT_TRANSLATE_NOOP("Templates", "The opening of the studio demo: volumetric beam, gold letters, sparks, anamorphic flare; write your own name"), studioIntro, false, true}};
    return list;
}
