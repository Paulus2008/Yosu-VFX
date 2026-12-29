// Documentary graphics as scenes: a map seen from above, a wall of evidence, a glass lower
// third, a chapter card.

#include "TemplateParts.h"

#include "backend/Effects/Stack/EffectChain.h"

#include <cmath>

namespace {

using namespace TemplateParts;
using Rgb = GraphWriter::Rgb;
constexpr auto Linear = KeyframeInterpolation::Linear;

int block(GraphWriter& w, int source, Vec3 at, Vec3 size, const Rgb& colour, float roughness, float metallic = 0.0F) {
    const int made = w.node("scene3d.mesh", {{"source", static_cast<float>(source)}, {"translateX", at.x}, {"translateY", at.y}, {"translateZ", at.z}, {"scaleX", size.x}, {"scaleY", size.y},
                                             {"scaleZ", size.z}, {"roughness", roughness}, {"metallic", metallic}});
    w.colour(made, "color", colour);
    return made;
}
constexpr int Cube = 1;
constexpr int Sphere = 3;

// The land of the map, in shares of its picture: one closed coast.
BezierShape coast(const GraphWriter& w, float x, float y, float size, unsigned seed) {
    BezierShape shape;
    constexpr int Points = 120;
    for (int i = 0; i < Points; ++i) {
        const float turn = 6.2831853F * static_cast<float>(i) / Points;
        const auto wave = [&](float times, float phase) { return std::sin(times * turn + phase + static_cast<float>(seed)); };
        const float reach = size * (1.0F + 0.24F * wave(2.0F, 0.4F) + 0.15F * wave(5.0F, 1.9F) + 0.09F * wave(9.0F, 4.1F) + 0.05F * wave(13.0F, 2.2F));
        BezierPoint point;
        point.x = w.shareX(x + 1.35F * reach * std::cos(turn));
        point.y = GraphWriter::shareY(y + reach * std::sin(turn));
        shape.points.push_back(point);
    }
    return shape;
}

} // namespace

// From far above down to three places: the map lies in space, pins stand on it and grow
// into columns, their numbers count, thin cloud drifts between the camera and the land.
int TemplateGraphs::mapZoom(GraphWriter& w) {
    int map = w.over(w.solid({0.012F, 0.035F, 0.07F}), w.solid({0.03F, 0.085F, 0.13F}), w.node("mask.gradient", {{"rotation", 20.0F}, {"length", w.pixels(1500.0F)}}));
    const float half = w.width() / 2.0F;
    const std::vector<BezierShape> land{coast(w, -0.12F * half, 20.0F, 330.0F, 3U), coast(w, 0.62F * half, -270.0F, 150.0F, 8U), coast(w, -0.74F * half, 330.0F, 110.0F, 14U)};
    map = w.over(map, w.solid({0.09F, 0.24F, 0.3F}), w.shapes(land, {{"feather", w.pixels(60.0F)}})); // the shelf
    map = w.over(map, w.solid({0.17F, 0.16F, 0.105F}), w.shapes(land, {{"feather", w.pixels(2.0F)}}));
    const int hills = w.after(w.shapes({coast(w, -0.18F * half, -30.0F, 170.0F, 21U), coast(w, 0.6F * half, -280.0F, 70.0F, 33U)}, {{"feather", w.pixels(120.0F)}}), "mask.transform");
    map = w.over(map, w.solid({0.33F, 0.29F, 0.21F}), hills);
    std::vector<BezierShape> grid;
    for (int line = -8; line <= 8; ++line) {
        grid.push_back(w.roundedBox({0.125F * static_cast<float>(line) * half, 0.0F, 1.6F, 1080.0F}, 0.0F));
        grid.push_back(w.roundedBox({0.0F, 67.5F * static_cast<float>(line), w.width(), 1.6F}, 0.0F));
    }
    map = w.over(map, w.solid({0.5F, 0.75F, 0.85F}, 0.2F), w.shapes(std::move(grid)));
    map = w.after(map, "stylize.filmGrain", {{"amount", 0.05F}, {"size", grain(w, 3.0F)}});
    // A map or a satellite picture on the media node covers the drawn one.
    map = w.over(map, w.node("composite.media", {{"fit", 1.0F}}));

    constexpr float Size = 10.0F; // m, the height of the map; its middle is the origin
    int scene = w.after(map, "scene3d.card", {{"rotateX", -90.0F}, {"uniformScale", Size}, {"roughness", 0.75F}});
    const struct {
        float x, z, height;
        double from;
        Rgb colour;
        const char* name;
        const char* figure;
    } places[] = {{-1.5F, 0.35F, 0.75F, 1.9, {1.0F, 0.42F, 0.05F}, "NORTHGATE", "1,240"},
                  {0.35F, -0.75F, 1.05F, 2.3, {0.1F, 0.72F, 0.85F}, "EAST HARBOUR", "3,815"},
                  {0.75F, 1.25F, 0.5F, 2.7, {1.0F, 0.78F, 0.12F}, "SOUTH PLAIN", "870"}};
    for (const auto& place : places) {
        const int column = block(w, Cube, {place.x, 0.0F, place.z}, {0.13F, 0.01F, 0.13F}, place.colour, 0.3F);
        w.colour(column, "emission", {0.12F * place.colour[0], 0.12F * place.colour[1], 0.12F * place.colour[2]});
        w.key(column, "scaleY", place.from, 0.01F);
        w.key(column, "scaleY", place.from + 0.9, place.height);
        w.key(column, "translateY", place.from, 0.005F);
        w.key(column, "translateY", place.from + 0.9, 0.5F * place.height);
        const int head = block(w, Sphere, {place.x, 0.1F, place.z}, {0.2F, 0.2F, 0.2F}, place.colour, 0.2F);
        w.colour(head, "emission", {0.7F * place.colour[0], 0.7F * place.colour[1], 0.7F * place.colour[2]});
        w.key(head, "translateY", place.from, 0.02F);
        w.key(head, "translateY", place.from + 0.9, place.height + 0.08F);
        scene = both(w, scene, both(w, column, head));
        const auto label = [&](const QString& text, float size, float above, const Rgb& colour) {
            const int words = w.node("scene3d.text", {{"size", size}, {"depth", 0.012F}, {"bold", 1.0F}, {"translateX", place.x}, {"translateY", place.height + above}, {"translateZ", place.z},
                                                      {"rotateX", -32.0F}, {"castShadows", 0.0F}, {"uniformScale", 0.0001F}});
            w.say(words, text);
            w.colour(words, "color", colour);
            w.colour(words, "emission", {0.35F * colour[0], 0.35F * colour[1], 0.35F * colour[2]});
            w.key(words, "uniformScale", place.from + 0.6, 0.0001F);
            w.key(words, "uniformScale", place.from + 1.1, 1.0F);
            scene = both(w, scene, words);
        };
        label(QLatin1String(place.figure), 0.34F, 0.52F, {1.0F, 1.0F, 1.0F});
        label(tr(place.name), 0.13F, 0.26F, place.colour);
    }

    const int sky = w.enter({{"end", 100000.0F}, {"previewVoxels", 0.0F}});
    const int out = w.node("simulation.output");
    const int cloud = w.node("simulation.volumeSource", {{"shape", 0.0F}, {"positionY", 2.6F}, {"sizeX", 9.0F}, {"sizeY", 0.5F}, {"sizeZ", 7.0F}, {"density", 0.07F}, {"temperature", 0.0F}, {"softness", 0.5F}, {"noise", 1.0F}});
    const int air = w.after(cloud, "simulation.volumeSolver", {{"centreY", 2.6F}, {"sizeX", 11.0F}, {"sizeY", 1.6F}, {"sizeZ", 9.0F}, {"resolution", 0.0F}, {"dissipation", 0.6F}, {"buoyancy", 0.0F}, {"weight", 0.0F},
                                                               {"turbulence", 0.3F}, {"turbulenceFrequency", 0.7F}, {"windX", 0.25F}, {"thickness", 0.45F}, {"fire", 0.0F}, {"objectShadow", 0.0F}});
    w.wire(air, out, EffectPorts::Second);
    w.leave();
    scene = both(w, scene, GraphWriter::output(sky, SimulationOutput::Volume));

    const int camera = w.node("scene3d.camera", {{"focalLength", 35.0F}, {"translateY", 9.4F}, {"translateZ", 0.6F}, {"rotateX", -86.0F}});
    const auto place = [&](double at, Vec3 to, float tilt, float turn, KeyframeInterpolation way) {
        w.key(camera, "translateX", at, to.x, way);
        w.key(camera, "translateY", at, to.y, way);
        w.key(camera, "translateZ", at, to.z, way);
        w.key(camera, "rotateX", at, tilt, way);
        w.key(camera, "rotateY", at, turn, way);
    };
    place(0.0, {0.0F, 9.4F, 0.6F}, -86.0F, 0.0F, KeyframeInterpolation::EaseInOut);
    place(2.6, {-0.5F, 3.3F, 5.3F}, -29.0F, -4.0F, Linear);
    place(8.0, {0.7F, 3.0F, 5.0F}, -28.0F, 6.0F, Linear);
    const int sun = w.node("scene3d.light", {{"intensity", 1.7F}, {"rotateX", -42.0F}, {"rotateY", 48.0F}});
    w.colour(sun, "color", {1.0F, 0.9F, 0.76F});
    const int render = shoot(w, scene, camera, {sun}, w.solid({0.015F, 0.03F, 0.05F}), {{"ambient", 0.25F}});
    const int blur = w.after(render, "blur.zdefocus", {{"size", 0.5F}, {"maximumBlur", w.pixels(18.0F)}, {"depthOfField", 1.4F}});
    w.key(blur, "focalPlane", 0.0, 9.4F);
    w.key(blur, "focalPlane", 2.6, 6.1F);
    const int glow = w.after(blur, "stylize.glow", {{"threshold", 0.9F}, {"radius", w.pixels(38.0F)}, {"intensity", 0.5F}});
    return w.after(glow, "stylize.vignette", {{"amount", 0.42F}, {"start", 0.55F}, {"softness", 0.9F}});
}

// Papers, photographs and notes hang before a dark wall, joined by threads; the camera
// flies along them, near ones pass out of focus.
int TemplateGraphs::evidenceWall(GraphWriter& w) {
    const float aspect = w.width() / 1080.0F;
    const auto paper = [&](const Rgb& tone, float edge) { return w.over(w.solid({0.0F, 0.0F, 0.0F}, 0.0F), w.solid(tone), w.shapes({w.roundedBox({0.0F, 0.0F, w.width() * edge, 1080.0F * 0.94F}, 6.0F)})); };
    // A typed page: lines of ink, one of them struck out, a stamp.
    const auto page = [&](const QString& head, unsigned seed) {
        int sheet = paper({0.8F, 0.76F, 0.66F}, 0.62F);
        std::vector<BezierShape> ink;
        for (int line = 0; line < 13; ++line) {
            const float length = 0.5F * w.width() * (0.62F + 0.38F * std::abs(std::sin(static_cast<float>(line * 7U + seed))));
            ink.push_back(w.roundedBox({-0.25F * w.width() + 0.5F * length, -230.0F + 52.0F * static_cast<float>(line), length, 15.0F}, 5.0F));
        }
        sheet = w.over(sheet, w.solid({0.1F, 0.1F, 0.11F}, 0.72F), w.shapes(std::move(ink)));
        sheet = w.over(sheet, w.solid({0.015F, 0.015F, 0.015F}), w.rectangle({0.03F * w.width(), -74.0F, 0.34F * w.width(), 34.0F}));
        const int title = w.words(head, 74.0F, 0.0F, -360.0F, {{"bold", 1.0F}});
        w.colour(title, "fill", {0.1F, 0.09F, 0.08F});
        w.wire(sheet, title);
        const int stamp = w.words(tr("CONFIDENTIAL"), 88.0F, 0.06F * w.width(), 250.0F, {{"bold", 1.0F}, {"rotation", -14.0F}, {"fillOpacity", 0.72F}});
        w.colour(stamp, "fill", {0.62F, 0.04F, 0.03F});
        w.wire(title, stamp);
        return stamp;
    };
    // A print with a white border: the clip, or what a media node gets.
    const auto print = [&](int picture, float grey) {
        const int inside = w.over(w.solid({grey, grey, grey}), picture);
        const int old = w.after(w.after(inside, "color.blackWhite", {{"amount", 0.85F}}), "color.film", {{"contrast", 0.3F}, {"fade", 0.2F}, {"highlightsBlue", -0.03F}});
        return w.over(paper({0.86F, 0.84F, 0.78F}, 0.96F), old, w.rectangle({0.0F, 0.0F, 0.89F * w.width(), 0.83F * 1080.0F}));
    };
    const int file = page(tr("FILE 27-B"), 3U);
    const int report = page(tr("WITNESS REPORT"), 11U);
    const int footage = print(Picture, 0.12F);
    const int first = print(w.node("composite.media", {{"fit", 1.0F}}), 0.2F);
    const int second = print(w.node("composite.media", {{"fit", 1.0F}}), 0.28F);

    int scene = block(w, Cube, {0.0F, 0.0F, -0.4F}, {24.0F, 9.0F, 0.1F}, {0.12F, 0.075F, 0.045F}, 0.95F);
    const struct {
        int picture;
        float x, y, z, size, turn;
    } hung[] = {{file, -3.3F, 0.35F, 0.0F, 1.7F, 4.0F},   {footage, -1.35F, -0.35F, 0.12F, 1.25F, -5.0F}, {first, 0.55F, 0.62F, 0.02F, 1.05F, 3.0F},
                {report, 2.0F, -0.5F, 0.1F, 1.7F, -3.0F}, {second, 3.75F, 0.5F, 0.0F, 1.2F, 6.0F},        {footage, 5.4F, -0.35F, 0.16F, 1.3F, -4.0F},
                {file, -5.2F, -0.6F, 0.08F, 1.6F, -7.0F}};
    Vec3 before{};
    int count = 0;
    for (const auto& each : hung) {
        scene = both(w, scene, w.after(each.picture, "scene3d.card", {{"translateX", each.x}, {"translateY", each.y}, {"translateZ", each.z}, {"rotateZ", each.turn}, {"rotateY", 0.6F * each.turn},
                                                                     {"uniformScale", each.size}, {"alphaMode", 1.0F}, {"culling", 2.0F}, {"roughness", 0.7F}}));
        const Vec3 pin{each.x, each.y + 0.42F * each.size, each.z + 0.05F};
        scene = both(w, scene, block(w, Sphere, pin, {0.075F, 0.075F, 0.075F}, {0.72F, 0.03F, 0.025F}, 0.25F));
        if (count > 0 && count < 6) { // the thread from the pin before
            const float dx = pin.x - before.x;
            const float dy = pin.y - before.y;
            const int thread = block(w, Cube, {0.5F * (pin.x + before.x), 0.5F * (pin.y + before.y), 0.5F * (pin.z + before.z) + 0.04F}, {std::hypot(dx, dy), 0.012F, 0.012F}, {0.75F, 0.02F, 0.02F}, 0.8F);
            w.set(thread, "rotateZ", std::atan2(dy, dx) * 57.29578F);
            scene = both(w, scene, thread);
        }
        before = pin;
        ++count;
    }
    const int note = w.node("scene3d.text", {{"size", 0.3F}, {"depth", 0.01F}, {"translateX", 0.7F}, {"translateY", -0.75F}, {"translateZ", 0.05F}, {"rotateZ", -4.0F}, {"italic", 1.0F}});
    w.say(note, tr("Who knew?"));
    w.colour(note, "color", {0.95F, 0.9F, 0.8F});
    scene = both(w, scene, note);

    const int camera = w.node("scene3d.camera", {{"focalLength", 40.0F}});
    const float back = aspect < 1.2F ? 1.5F : 1.0F;
    const auto fly = [&](double at, Vec3 to, float round, float down, KeyframeInterpolation way) {
        w.key(camera, "translateX", at, to.x, way);
        w.key(camera, "translateY", at, to.y, way);
        w.key(camera, "translateZ", at, to.z * back, way);
        w.key(camera, "rotateY", at, round, way);
        w.key(camera, "rotateX", at, down, way);
    };
    fly(0.0, {-5.2F, 0.5F, 3.3F}, -38.0F, -5.0F, KeyframeInterpolation::EaseInOut);
    fly(3.0, {-1.9F, -0.15F, 2.6F}, -11.0F, 0.0F, KeyframeInterpolation::EaseInOut);
    fly(6.0, {2.2F, 0.05F, 2.3F}, 12.0F, 0.0F, KeyframeInterpolation::EaseInOut);
    fly(9.0, {0.4F, 0.1F, 6.4F}, 0.0F, 0.0F, KeyframeInterpolation::EaseInOut);
    const int lamp = w.node("scene3d.light", {{"type", 2.0F}, {"intensity", 13.0F}, {"cone", 74.0F}, {"penumbra", 24.0F}, {"translateX", -0.6F}, {"translateY", 4.2F}, {"translateZ", 3.6F}, {"rotateX", -49.0F}, {"shadowSoftness", 0.05F}});
    w.colour(lamp, "color", {1.0F, 0.76F, 0.5F});
    const int window = w.node("scene3d.light", {{"intensity", 0.35F}, {"rotateX", -12.0F}, {"rotateY", -62.0F}, {"shadows", 0.0F}});
    w.colour(window, "color", {0.45F, 0.62F, 1.0F});
    const int render = shoot(w, scene, camera, {lamp, window}, w.solid({0.008F, 0.007F, 0.006F}), {{"ambient", 0.05F}});
    const int blur = w.after(render, "blur.zdefocus", {{"size", 0.75F}, {"maximumBlur", w.pixels(24.0F)}, {"depthOfField", 0.25F}});
    w.key(blur, "focalPlane", 0.0, 3.6F * back);
    w.key(blur, "focalPlane", 3.0, 2.6F * back);
    w.key(blur, "focalPlane", 6.0, 2.3F * back);
    w.key(blur, "focalPlane", 9.0, 6.4F * back);
    const int halation = w.after(blur, "stylize.glow", {{"threshold", 0.55F}, {"radius", w.pixels(22.0F)}, {"intensity", 0.5F}});
    w.colour(halation, "tint", {1.0F, 0.3F, 0.1F});
    const int film = w.after(halation, "color.film", {{"contrast", 0.35F}, {"shadowsBlue", 0.012F}, {"highlightsRed", 0.01F}});
    return w.after(w.after(film, "stylize.filmGrain", {{"amount", 0.1F}, {"size", grain(w, 1.8F)}}), "stylize.vignette", {{"amount", 0.5F}, {"start", 0.5F}, {"softness", 0.9F}});
}

// Frosted glass over the picture, a line of light along it, three lines of type.
int TemplateGraphs::glassLowerThird(GraphWriter& w) {
    const float left = -0.44F * w.width();
    const Box glass{left + 370.0F, 342.0F, 740.0F, 200.0F};
    const int pane = w.shapes({w.roundedBox(glass, 16.0F)});
    const int moving = w.after(pane, "mask.transform");
    w.key(moving, "offsetX", 0.0, w.pixels(-900.0F));
    w.key(moving, "offsetX", 0.7, 0.0F);
    const int shadow = w.after(w.shapes({w.roundedBox({glass.x + 6.0F, glass.y + 14.0F, glass.width, glass.height}, 20.0F)}, {{"feather", w.pixels(46.0F)}}), "mask.transform");
    w.key(shadow, "offsetX", 0.0, w.pixels(-900.0F));
    w.key(shadow, "offsetX", 0.7, 0.0F);
    int out = w.over(Picture, w.solid({0.0F, 0.0F, 0.0F}, 0.4F), shadow);
    const int frosted = w.after(w.after(Picture, "blur.gaussian", {{"radius", w.pixels(34.0F)}}), "color.correction", {{"exposure", -0.35F}, {"saturation", 1.25F}});
    out = w.over(out, frosted, moving);
    out = w.over(out, w.solid({0.03F, 0.045F, 0.07F}, 0.42F), moving);
    const Box edge{left + 4.0F, 342.0F, 8.0F, 200.0F};
    const int accent = w.rectangle(edge);
    w.key(accent, "height", 0.35, 0.0F);
    w.key(accent, "height", 0.8, edge.height / 1080.0F);
    out = w.over(out, w.solid(Accent), accent);
    const Box line{left + 330.0F, 376.0F, 580.0F, 2.5F};
    const int drawn = w.rectangle(line);
    openRight(w, drawn, line, 0.55, 1.15);
    out = w.over(out, w.solid({1.0F, 1.0F, 1.0F}, 0.55F), drawn);
    out = written(w, out, tr("First Last"), 62.0F, left + 42.0F, 328.0F, 0.45, {{"bold", 1.0F}});
    out = written(w, out, tr("Investigative journalist"), 31.0F, left + 42.0F, 407.0F, 0.7, {{"tracking", 0.02F}});
    out = written(w, out, tr("BERLIN  -  2026"), 22.0F, left + 42.0F, 281.0F, 0.9, {{"tracking", 0.18F}});
    w.colour(out, "fill", {1.0F, 0.62F, 0.3F});
    return out;
}

// The picture falls back out of focus; a large number, a line, the name of the chapter.
int TemplateGraphs::chapterCard(GraphWriter& w) {
    const int soft = w.after(Picture, "blur.gaussian", {{"radius", 0.0F}});
    w.key(soft, "radius", 0.0, 0.0F);
    w.key(soft, "radius", 0.9, w.pixels(42.0F));
    const int dim = w.after(soft, "color.correction", {{"exposure", 0.0F}, {"saturation", 0.75F}});
    w.key(dim, "exposure", 0.0, 0.0F);
    w.key(dim, "exposure", 0.9, -1.7F);
    int out = w.after(dim, "stylize.vignette", {{"amount", 0.4F}, {"start", 0.5F}, {"softness", 0.9F}});
    const float left = -0.36F * w.width();
    const int number = w.words(tr("02"), 400.0F, left - 10.0F, -40.0F, {{"alignment", 0.0F}, {"bold", 1.0F}, {"fillOpacity", 0.06F}});
    w.fadeIn(number, 0.3, 1.2);
    w.key(number, "positionX", 0.3, w.pixels(left - 70.0F));
    w.key(number, "positionX", 6.0, w.pixels(left + 20.0F), Linear);
    w.wire(out, number);
    const Box line{left + 330.0F, 40.0F, 660.0F, 4.0F};
    const int drawn = w.rectangle(line);
    openRight(w, drawn, line, 0.5, 1.4);
    out = w.over(number, w.solid(Accent), drawn);
    out = written(w, out, tr("CHAPTER TWO"), 34.0F, left, -150.0F, 0.6, {{"tracking", 0.32F}});
    out = written(w, out, tr("The Paper Trail"), 118.0F, left, -40.0F, 0.8, {{"bold", 1.0F}});
    return written(w, out, tr("What the archive never meant to keep"), 38.0F, left, 98.0F, 1.2, {{"tracking", 0.02F}});
}
