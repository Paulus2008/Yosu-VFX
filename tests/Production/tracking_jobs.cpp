// Jobs 6 to 9: things put into filmed pictures. The footage is traced here from a known
// camera, so where something belongs in every frame is known too.

#include "Footage.h"

#include "App/Tracking/CameraTrackResults.h"
#include "backend/Effects/Defocus/FocusProbe.h"
#include "backend/Tracking/Camera/CameraGeometry.h"
#include "backend/Tracking/Camera/CameraTrackBinding.h"

#include <QFile>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>

namespace production {

namespace {

using namespace TemplateParts;
using namespace CameraGeometry;
using CameraTrackBinding::Placement;

// --- a traced picture -----------------------------------------------------------

struct Eye {
    Placement place;
    double focal = 35.0; // on 36 mm

    std::optional<QPointF> pixelOf(const V3& world, const QSize& size) const {
        const Placement back = place.inverse();
        const V3 p = back.rotation * world + back.position;
        const double f = focal / 36.0 * size.width();
        return p.z < -1e-6 ? std::optional(QPointF(0.5 * size.width() + f * p.x / -p.z, 0.5 * size.height() - f * p.y / -p.z)) : std::nullopt;
    }
    V3 rayAt(const QPointF& pixel, const QSize& size) const {
        const double f = focal / 36.0 * size.width();
        return place.rotation * V3{(pixel.x() - 0.5 * size.width()) / f, -(pixel.y() - 0.5 * size.height()) / f, -1.0};
    }
};

// `seen`: the colour (0 .. 1) along a ray.
QImage traced(const QSize& size, const Eye& eye, const std::function<V3(const V3& from, const V3& way)>& seen) {
    return sampled(size, 2, [&](double x, double y) { return seen(eye.place.position, eye.rayAt({x, y}, size)); });
}

// A room: the ground, and a wall far behind.
constexpr double Wall = -9.0;
V3 roomAt(const V3& from, const V3& way) {
    double nearest = std::numeric_limits<double>::max();
    V3 colour{0.35, 0.4, 0.5};
    if (way.y < -1e-9) {
        const V3 p = from + way * (-from.y / way.y);
        if (p.z > Wall) {
            nearest = -from.y / way.y;
            colour = textured({p.x, 0.0, p.z}, {0.62, 0.6, 0.5}, 0.4, 11);
        }
    }
    if (way.z < -1e-9) {
        const double t = (Wall - from.z) / way.z;
        if (t < nearest) {
            const V3 p = from + way * t;
            colour = textured({p.x, p.y, 0.0}, {0.4, 0.5, 0.66}, 0.9, 31);
        }
    }
    return colour;
}

Eye standing(const V3& position, double pitch, double yaw, double focal = 35.0) { return {{eulerRotation({pitch, yaw, 0.0}, 2), position}, focal}; }

// --- the trackers, as the panels run them ------------------------------------------

std::shared_ptr<const CameraTrackAnalysis> tracked(Film& film, const QString& source, int length, EffectStack stack, const char* tracker) {
    const int node = nodeOf(stack, tracker);
    const TimelineClip clip = clipOf(film, source, length);
    const std::unique_ptr<TrackFrameSource> pictures = trackedPictures(film, stack, node, clip);
    // Of an object mask: what it is computed from.
    const auto footage = [&](const QString&) { return std::optional(AnalysisFootage::of(source, {}, film.request().mediaTimebases.value(source), film.rate(), FrameRateConversion::Nearest, film.request().color)); };
    CameraTrackJob job;
    require(CameraTrackResults::buildJob(stack, node, clip, film.rate(), static_cast<float>(film.size().width()) / static_cast<float>(film.size().height()), footage, &job), "a job for the tracker");
    CameraTrackRunResult run = runCameraTrackAnalysis(job, *pictures, nullptr, {});
    const CameraTrackResults::Applied applied = CameraTrackResults::apply(&stack, node, std::move(run.analysis));
    std::printf("   tracked: %d of %d frames, %.2f px\n", applied.solved, applied.frames, applied.error);
    require(applied.ok && applied.solved == length && applied.error < 1.0, "the footage is tracked");
    return stack.instances()[static_cast<std::size_t>(stack.indexOfNode(node))].cameraTrack;
}

Placement cameraOf(const CameraTrackAnalysis& track, int frame) { return CameraTrackBinding::placementOf(*track.solve.solvedAt(frame)); }

// The middle of the pixels `is` holds for, and how many there are.
std::pair<QPointF, int> middleOf(const QImage& picture, const std::function<bool(QRgb)>& is) {
    double x = 0.0;
    double y = 0.0;
    int count = 0;
    for (int row = 0; row < picture.height(); ++row) {
        const auto* line = reinterpret_cast<const QRgb*>(picture.constScanLine(row));
        for (int column = 0; column < picture.width(); ++column) {
            if (is(line[column])) {
                x += column + 0.5;
                y += row + 0.5;
                ++count;
            }
        }
    }
    return {QPointF(x / std::max(count, 1), y / std::max(count, 1)), count};
}
double between(const QPointF& a, const QPointF& b) { return std::hypot(a.x() - b.x(), a.y() - b.y()); }

} // namespace

// A tracked shot, a mesh of a file on its ground: lit by a sky, its shadow caught, on a
// polished plate that mirrors it, blurred as the camera moves.
void photorealPlate() {
    Film film("6 photoreal 3D in footage");
    constexpr int Length = 36;
    const auto eye = [](int frame) {
        const double t = static_cast<double>(frame) / (Length - 1);
        return standing({-0.7 + 1.4 * t, 1.6, 4.6 - 0.9 * t}, -13.0, -5.0 + 11.0 * t);
    };
    std::vector<QImage> shot;
    for (int frame = 0; frame < Length; ++frame) {
        shot.push_back(traced(film.size(), eye(frame), roomAt));
    }
    const QString plate = film.shoot("dolly.mov", Length, [&](int frame) { return shot[static_cast<std::size_t>(frame)]; });

    GraphWriter tracking = film.writer();
    const auto track = tracked(film, plate, Length, tracking.take(tracking.after(Picture, "scene3d.cameraTracker", {{"cameraHeight", 1.6F}})), "scene3d.cameraTracker");

    // Where a click on the ground of the first frame is, in the solved and in the real world.
    const QPointF click(0.52 * film.size().width(), 0.66 * film.size().height());
    const auto groundAt = [&](const Eye& from) {
        const V3 way = from.rayAt(click, film.size());
        return from.place.position + way * (-from.place.position.y / way.y);
    };
    const V3 here = groundAt({cameraOf(*track, 0), 35.0});
    const V3 there = groundAt(eye(0));
    constexpr double Side = 0.5;

    QFile file(film.path("box.obj"));
    require(file.open(QIODevice::WriteOnly) && file.write("mtllib box.mtl\no Box\nv -0.25 0 -0.25\nv 0.25 0 -0.25\nv 0.25 0.5 -0.25\nv -0.25 0.5 -0.25\nv -0.25 0 0.25\nv 0.25 0 0.25\n"
                                                          "v 0.25 0.5 0.25\nv -0.25 0.5 0.25\nusemtl paint\nf 4 3 2 1\nf 5 6 7 8\nf 1 2 6 5\nf 2 3 7 6\nf 3 4 8 7\nf 4 1 5 8\n") > 0,
            "a mesh file");
    file.close();
    QFile look(film.path("box.mtl"));
    require(look.open(QIODevice::WriteOnly) && look.write("newmtl paint\nKd 0.9 0.02 0.02\nPr 0.35\nPm 0\n") > 0, "its materials");
    look.close();

    const auto graph = [&](bool polished) {
        GraphWriter w = film.writer();
        const int solve = w.after(Picture, "scene3d.cameraTracker", {{"cameraHeight", 1.6F}});
        const auto x = static_cast<float>(here.x);
        const auto z = static_cast<float>(here.z);
        const int box = w.node("scene3d.mesh", {{"source", 0.0F}, {"translateX", x}, {"translateY", 0.012F}, {"translateZ", z}});
        w.say(box, film.path("box.obj"));
        const int mirror = w.node("scene3d.mesh", {{"source", 1.0F}, {"translateX", x}, {"translateY", 0.005F}, {"translateZ", z + 0.4F}, {"scaleX", 0.6F}, {"scaleY", 0.01F}, {"scaleZ", 0.9F}, {"roughness", 0.04F}, {"metallic", 1.0F}});
        w.colour(mirror, "color", {0.35F, 0.35F, 0.35F});
        const int ground = w.node("scene3d.mesh", {{"source", 2.0F}, {"translateX", x}, {"translateZ", z}, {"scaleX", 9.0F}, {"scaleZ", 9.0F}, {"shading", 2.0F}});
        const int sky = w.node("scene3d.light", {{"type", 3.0F}, {"intensity", 1.0F}, {"environmentShadows", 1.0F}});
        const int window = w.node("mask.ellipse", {{"centerX", 0.3F}, {"centerY", 0.2F}, {"width", 0.25F}, {"height", 0.25F}, {"feather", w.pixels(80.0F)}});
        w.wire(w.over(w.solid({0.35F, 0.4F, 0.5F}), w.solid({6.0F, 5.4F, 4.6F}), window), sky);
        const int camera = w.node("scene3d.camera");
        w.wire(solve, camera, EffectPorts::Motion);
        return w.take(shoot(w, both(w, both(w, box, mirror), ground), camera, {sky}, Picture, {{"ambient", 0.0F}, {"motionBlur", 1.0F}, {"reflections", polished ? 1.0F : 0.0F}}));
    };
    const auto placed = [&](bool polished) {
        EffectStack stack = graph(polished);
        stack.setCameraTrack(stack.indexOfNode(nodeOf(stack, "scene3d.cameraTracker")), track);
        return stack;
    };
    film.add(plate, 0, Length, placed(true));
    film.add(plate, Length, Length, placed(false));
    film.finish({}, true);

    const auto red = [](QRgb c) { return qRed(c) > std::max(qGreen(c), qBlue(c)) + 60; };
    double worst = 0.0;
    for (const int frame : {0, 12, 24, Length - 1}) {
        // Of the plain one: a mirror shows red as well.
        const auto [middle, count] = middleOf(film.frame(Length + frame), red);
        // The same measure of the same box, traced where it really belongs.
        const QImage truth = traced(film.size(), eye(frame), [&](const V3& from, const V3& way) {
            double enter = 0.0;
            double leave = 1e9;
            const double low[3] = {there.x - Side / 2, 0.012, there.z - Side / 2};
            const double high[3] = {there.x + Side / 2, 0.012 + Side, there.z + Side / 2};
            for (int axis = 0; axis < 3; ++axis) {
                const double a = (low[axis] - from[axis]) / way[axis];
                const double b = (high[axis] - from[axis]) / way[axis];
                enter = std::max(enter, std::min(a, b));
                leave = std::min(leave, std::max(a, b));
            }
            return enter < leave ? V3{1.0, 0.0, 0.0} : V3{};
        });
        const auto [real, area] = middleOf(truth, red);
        require(count > 400 && area > 400, QStringLiteral("6: the box is in the picture (%1, %2)").arg(count).arg(area));
        worst = std::max(worst, between(middle, real));
    }
    std::printf("   the box stands within %.2f px of its place\n", worst);
    check(worst < 5.0, "6: the box stays where it was put");

    const QImage last = film.frame(Length + 20);
    const auto [box, count] = middleOf(last, red);
    const double half = 0.5 * std::sqrt(count);
    // Beside the plate the catcher takes light away and leaves the rest of the shot alone.
    const QRect near(static_cast<int>(box.x() - 1.9 * half), static_cast<int>(box.y() + 0.4 * half), static_cast<int>(0.6 * half), static_cast<int>(0.5 * half));
    const double before = luma(mean(shot[20], near));
    const double after = luma(mean(last, near));
    const double untouched = apart(shot[20], last, QRect(0, 0, film.size().width(), film.size().height() / 5));
    std::printf("   the ground by the box %.1f -> %.1f, the wall differs by %.2f\n", before, after, untouched);
    check(after < before - 0.8 && after > 0.4 * before, "6: its shadow lies on the filmed ground");
    check(untouched < 2.0, "6: the rest of the shot stays as it was");
    const QRect below(static_cast<int>(box.x() - 0.6 * half), static_cast<int>(box.y() + 1.45 * half), static_cast<int>(1.2 * half), static_cast<int>(0.5 * half));
    const Rgb mirrored = mean(film.frame(20), below);
    const Rgb plain = mean(last, below);
    std::printf("   the plate before it: %.0f %.0f %.0f with reflections, %.0f %.0f %.0f without\n", mirrored[0], mirrored[1], mirrored[2], plain[0], plain[1], plain[2]);
    check(mirrored[0] - mirrored[2] > plain[0] - plain[2] + 15.0, "6: the plate mirrors the box");
}

// A painting thrown from its camera onto simple geometry, seen by one that moves on.
void projectedPainting() {
    Film film("7 projected matte painting");
    constexpr int Length = 48;
    const V3 stands{0.0, 1.7, 5.0};
    const Eye painter = standing(stands, -6.0, 0.0, 28.0);
    const auto eye = [&](int frame) {
        const double t = static_cast<double>(frame) / (Length - 1);
        return standing(stands + V3{1.1 * t, 0.25 * t, -1.6 * t}, -6.0 - 2.0 * t, 5.0 * t, 40.0);
    };
    const QString painting = film.still("painting.png", traced(film.size(), painter, roomAt));
    GraphWriter w = film.writer();
    const auto camera = [&](const Eye& from, const V3& angles) {
        return w.node("scene3d.camera", {{"translateX", static_cast<float>(from.place.position.x)}, {"translateY", static_cast<float>(from.place.position.y)}, {"translateZ", static_cast<float>(from.place.position.z)},
                                         {"rotateX", static_cast<float>(angles.x)}, {"rotateY", static_cast<float>(angles.y)}, {"rotationOrder", 2.0F}, {"focalLength", static_cast<float>(from.focal)}});
    };
    const int projector = camera(painter, {-6.0, 0.0, 0.0});
    const auto wear = [&](int mesh) {
        w.wire(Picture, mesh, EffectPorts::Second);
        w.wire(projector, mesh, 6);
        return mesh;
    };
    const int ground = wear(w.node("scene3d.mesh", {{"source", 2.0F}, {"scaleX", 40.0F}, {"scaleZ", 40.0F}, {"shading", 1.0F}}));
    const int wall = wear(w.node("scene3d.mesh", {{"source", 2.0F}, {"translateZ", static_cast<float>(Wall)}, {"rotateX", 90.0F}, {"scaleX", 40.0F}, {"scaleZ", 40.0F}, {"shading", 1.0F}}));
    const int moving = camera(eye(0), {-6.0, 0.0, 0.0});
    for (const auto& [value, end] : {std::pair("translateX", 1.1F), std::pair("translateY", 1.95F), std::pair("translateZ", 3.4F), std::pair("rotateX", -8.0F), std::pair("rotateY", 5.0F)}) {
        const float start = value == std::string("translateY") ? 1.7F : value == std::string("translateZ") ? 5.0F : value == std::string("rotateX") ? -6.0F : 0.0F;
        w.key(moving, value, 0.0, start, KeyframeInterpolation::Linear);
        w.key(moving, value, (Length - 1) / 24.0, end, KeyframeInterpolation::Linear);
    }
    const EffectStack graph = w.take(shoot(w, both(w, ground, wall), moving, {}, w.solid({1.0F, 0.0F, 1.0F})));
    film.add(painting, 0, Length, graph);
    film.finish({}, true);

    // From wherever it is seen: as if the painting were the place.
    const QRect inner = QRect(QPoint(), film.size()).adjusted(60, 40, -60, -40);
    double worst = 0.0;
    for (const int frame : {0, 16, 32, Length - 1}) {
        worst = std::max(worst, apart(film.frame(frame), traced(film.size(), eye(frame), roomAt), inner));
    }
    const double moved = apart(film.frame(0), film.frame(Length - 1), inner);
    std::printf("   off the real place by %.2f of 255 at most, while the picture changes by %.2f\n", worst, moved);
    check(worst < 7.0 && moved > 2.5 * worst, "7: the projection holds while the camera moves");
}

// Houses of several renders and photographs on cards, smoke between them as deep
// samples; a click finds the distance to focus on.
void foggyCity() {
    Film film("8 deep foggy city");
    constexpr int Length = 40;
    struct City {
        EffectStack stack;
        int blur = 0;
    };
    const auto city = [&](float focus) {
        GraphWriter w = film.writer();
        const int camera = w.node("scene3d.camera", {{"translateY", 1.6F}, {"translateZ", 0.0F}});
        w.key(camera, "translateX", 0.0, -0.3F, KeyframeInterpolation::Linear);
        w.key(camera, "translateX", Length / 24.0, 0.3F, KeyframeInterpolation::Linear);
        const int sun = w.node("scene3d.light", {{"intensity", 2.2F}, {"rotateX", -35.0F}, {"rotateY", 40.0F}});
        const int none = w.solid({0.0F, 0.0F, 0.0F}, 0.0F);
        const auto block = [&](float x, float z, float height) {
            const int house = w.node("scene3d.mesh", {{"source", 1.0F}, {"translateX", x}, {"translateY", height / 2.0F - 1.5F}, {"translateZ", z}, {"scaleX", 1.3F}, {"scaleY", height}, {"scaleZ", 1.3F}, {"roughness", 0.8F}});
            w.wire(Picture, house, EffectPorts::Second); // windows
            return house;
        };
        // Near and far houses in renders of their own, a photograph on a card behind.
        const int front = shoot(w, both(w, block(-1.7F, -5.0F, 4.4F), block(2.2F, -6.5F, 3.6F)), camera, {sun}, none);
        const int back = shoot(w, both(w, both(w, block(-3.4F, -16.0F, 8.0F), block(0.6F, -15.0F, 6.5F)), block(4.6F, -17.0F, 9.0F)), camera, {sun}, none);
        const int card = w.after(Picture, "scene3d.card", {{"translateY", 3.0F}, {"translateZ", -30.0F}, {"uniformScale", 18.0F}});
        const int photo = shoot(w, card, camera, {}, none, {{"headlight", 0.0F}});

        const int cameras = w.node("scene3d.cameraManager");
        w.wire(camera, cameras);
        const int lights = w.node("scene3d.lightManager");
        w.wire(sun, lights);
        const int room = w.enter({{"end", 200.0F}});
        const int out = w.node("simulation.output");
        const int bank = w.node("simulation.volumeSource", {{"shape", 0.0F}, {"positionY", 0.2F}, {"positionZ", -10.5F}, {"sizeX", 9.0F}, {"sizeY", 1.6F}, {"sizeZ", 3.0F}, {"density", 0.6F}, {"temperature", 0.6F}, {"softness", 0.5F}, {"noise", 0.8F}});
        const int smoke = w.after(bank, "simulation.volumeSolver", {{"centreY", 1.6F}, {"centreZ", -10.5F}, {"sizeX", 12.0F}, {"sizeY", 6.0F}, {"sizeZ", 5.0F}, {"resolution", 0.0F}, {"buoyancy", 1.0F}, {"thickness", 0.5F}, {"fire", 0.0F}, {"turbulence", 1.0F}});
        w.wire(smoke, out, EffectPorts::Second);
        w.leave();
        w.wire(both(w, camera, sun), room, EffectPorts::CameraDock);

        int deep = w.after(front, "deep.fromimage");
        for (const int next : {w.after(back, "deep.fromimage"), w.after(photo, "deep.fromimage"), GraphWriter::output(room, SimulationOutput::Deep)}) {
            const int merge = w.after(deep, "deep.merge");
            w.wire(next, merge, EffectPorts::Second);
            deep = merge;
        }
        const int flat = w.over(w.solid({0.02F, 0.025F, 0.035F}), w.after(deep, "deep.toimage"));
        const int blur = w.after(flat, "blur.zdefocus", {{"focalPlane", focus}, {"size", 0.5F}, {"maximumBlur", w.pixels(40.0F)}});
        w.wire(w.after(deep, "deep.toimage"), blur, EffectPorts::Second);
        City made{w.take(blur), 0};
        made.blur = nodeOf(made.stack, "blur.zdefocus");
        return made;
    };
    // Lit windows: something to be sharp or not.
    const QString photo = film.still("windows.png", painted(film.size(), [](int x, int y) {
        const bool window = x % 48 > 14 && x % 48 < 36 && y % 40 > 12 && y % 40 < 30;
        return window ? QColor(250, 214, 140) : QColor(58, 60, 72);
    }));

    // The click of the eyedropper on both houses.
    const City asked = city(5.0F);
    const auto clicked = [&](const QPointF& at) {
        const std::optional<FocusProbe> probe = FocusProbe::of(asked.stack, asked.blur, 20);
        require(probe.has_value(), "8: the node has its depth");
        return probe->distanceAt(film.numbers(photo, probe->graph, 20), at);
    };
    const std::optional<float> near = clicked({0.2, 0.5});
    const std::optional<float> far = clicked({0.54, 0.42});
    require(near && far, "8: the click finds a distance");
    std::printf("   clicked: %.2f m and %.2f m\n", static_cast<double>(*near), static_cast<double>(*far));
    check(std::abs(*near - 4.35F) < 0.15F && std::abs(*far - 14.35F) < 0.3F, "8: the distance of the house under the click");

    film.add(photo, 0, Length, city(*near).stack);
    film.add(photo, Length, Length, city(*far).stack);
    film.finish({}, true);

    // How sharp the windows are.
    const auto edges = [](const QImage& picture, const QRect& area) {
        double sum = 0.0;
        for (int y = area.top(); y <= area.bottom(); ++y) {
            for (int x = area.left(); x < area.right(); ++x) {
                sum += std::abs(qGray(picture.pixel(x, y)) - qGray(picture.pixel(x + 1, y)));
            }
        }
        return sum / (area.width() * area.height());
    };
    const auto [w, h] = std::pair(film.size().width(), film.size().height());
    const QRect front(w * 14 / 100, h * 35 / 100, w * 14 / 100, h * 20 / 100);
    const QRect back(w * 51 / 100, h * 34 / 100, w * 6 / 100, h * 12 / 100);
    const double sharp[2] = {edges(film.frame(20), front), edges(film.frame(20), back)};
    const double turned[2] = {edges(film.frame(Length + 20), front), edges(film.frame(Length + 20), back)};
    std::printf("   detail of the near and far house: %.2f %.2f, focus moved back: %.2f %.2f\n", sharp[0], sharp[1], turned[0], turned[1]);
    check(sharp[0] > 1.5 * turned[0] && turned[1] > 1.3 * sharp[1], "8: what was clicked on is sharp, the other is not");
}

// A thing turned and carried by hand, a hologram and a swarm of light that go with it.
void trackedHologram() {
    Film film("9 tracked hologram");
    constexpr int Length = 40;
    const Eye eye = standing({0.0, 0.0, 5.0}, 0.0, 0.0);
    const auto object = [](int frame) {
        const double t = frame / static_cast<double>(Length - 1);
        return Placement{eulerRotation({10.0 * std::sin(3.0 * t), -25.0 + 55.0 * t, 5.0 * t}, 0), {-0.55 + 0.9 * t, -0.25 + 0.15 * std::sin(4.0 * t), 1.5 - 0.9 * t}};
    };
    const V3 half{0.5, 0.35, 0.4};
    const QString shot = film.shoot("hand.mov", Length, [&](int frame) {
        const Placement back = object(frame).inverse();
        return traced(film.size(), eye, [&](const V3& from, const V3& way) {
            const V3 start = back.rotation * from + back.position;
            const V3 ray = back.rotation * way;
            double enter = 0.0;
            double leave = 1e9;
            for (int axis = 0; axis < 3; ++axis) {
                const double a = (-half[axis] - start[axis]) / ray[axis];
                const double b = (half[axis] - start[axis]) / ray[axis];
                enter = std::max(enter, std::min(a, b));
                leave = std::min(leave, std::max(a, b));
            }
            return enter < leave ? textured(start + ray * enter, {0.25, 1.0, 0.35}, 0.09, 5) : textured(way * 9.0, {0.42, 0.42, 0.45}, 0.7, 8);
        });
    });
    const auto tracker = [&](GraphWriter& w, float distance) {
        const int solve = w.after(Picture, "scene3d.objectTracker", {{"objectDistance", distance}});
        // It is green, the wall is not: what the keyer takes away is what to follow.
        const int green = w.after(Picture, "mask.chroma", {{"tolerance", 0.12F}, {"softness", 0.05F}, {"invert", 1.0F}});
        w.colour(green, "key", {0.25F, 1.0F, 0.35F});
        w.wire(green, solve, EffectPorts::Mask);
        return solve;
    };
    // Its size from one known length: how far it was carried.
    const auto pathOf = [&](const auto& cameraAt) { return norm(cameraAt(Length - 1) - cameraAt(0)); };
    const double real = pathOf([&](int f) { return (object(f).inverse() * eye.place).position; });
    GraphWriter first = film.writer();
    const auto guess = tracked(film, shot, Length, first.take(tracker(first, 5.0F)), "scene3d.objectTracker");
    const auto distance = static_cast<float>(5.0 * real / pathOf([&](int f) { return cameraOf(*guess, f).position; }));
    GraphWriter second = film.writer();
    const auto track = tracked(film, shot, Length, second.take(tracker(second, distance)), "scene3d.objectTracker");

    const auto graph = [&](bool swarm) {
        GraphWriter w = film.writer();
        const int solve = tracker(w, distance);
        const int words = w.node("scene3d.text", {{"size", 0.3F}, {"depth", 0.03F}, {"bold", 1.0F}, {"translateY", 0.75F}, {"shading", 1.0F}});
        w.say(words, QStringLiteral("UNIT"));
        w.colour(words, "color", {1.0F, 0.0F, 0.9F});
        w.wire(solve, words);
        int scene = words;
        if (swarm) {
            const int room = w.enter({{"end", 200.0F}});
            const int out = w.node("simulation.output");
            const int sparks = w.node("simulation.particleEmitter", {{"shape", 1.0F}, {"sizeX", 1.3F}, {"sizeY", 1.0F}, {"sizeZ", 1.3F}, {"rate", 1500.0F}, {"most", 6000.0F}, {"life", 1.0F}, {"speed", 0.05F}, {"look", 2.0F}, {"sizeBirth", 0.015F}, {"sizeDeath", 0.004F}, {"emission", 3.0F}});
            w.colour(sparks, "colorBirth", {0.2F, 0.7F, 1.0F});
            w.wire(w.after(sparks, "simulation.particleForce", {{"kind", 3.0F}, {"strength", 1.2F}, {"directionY", 1.0F}, {"response", 4.0F}}), out);
            w.leave();
            w.wire(solve, room, EffectPorts::Motion);
            scene = both(w, words, GraphWriter::output(room, SimulationOutput::Particles));
        }
        const int camera = w.node("scene3d.camera", {{"translateZ", 5.0F}});
        EffectStack stack = w.take(shoot(w, scene, camera, {}, Picture));
        stack.setCameraTrack(stack.indexOfNode(nodeOf(stack, "scene3d.objectTracker")), track);
        return stack;
    };
    film.add(shot, 0, Length, graph(false));
    film.add(shot, Length, Length, graph(true));
    film.finish({}, true);

    // Where the words float: put there in the first frame, carried by the real thing since.
    const Placement start = cameraOf(*track, 0);
    const V3 seen = start.inverse().rotation * V3{0.0, 0.75, 0.0} + start.inverse().position;
    const V3 held = object(0).inverse().rotation * (eye.place.rotation * seen + eye.place.position) + object(0).inverse().position;
    const auto pink = [](QRgb c) { return qRed(c) > 120 && qBlue(c) > 100 && qGreen(c) < 60; };
    double worst = 0.0;
    double way = 0.0;
    const auto [begin, there] = middleOf(film.frame(0), pink);
    require(there > 100, "9: the words are in the picture");
    const QPointF off = begin - *eye.pixelOf(object(0).rotation * held + object(0).position, film.size()); // of the middle of the letters
    for (int frame = 4; frame < Length; frame += 5) {
        const auto [middle, count] = middleOf(film.frame(frame), pink);
        const QPointF expected = *eye.pixelOf(object(frame).rotation * held + object(frame).position, film.size()) + off;
        worst = std::max(worst, count > 100 ? between(middle, expected) : 1e9);
        way = std::max(way, between(middle, begin));
    }
    std::printf("   the words stay within %.2f px on a way of %.0f px\n", worst, way);
    check(worst < 8.0 && way > 60.0, "9: the hologram goes with the thing");
    // The swarm goes along as well: about the thing, early and late.
    for (const int frame : {10, Length - 3}) {
        const Change light = changed(film.frame(frame), film.frame(Length + frame), 60);
        const QPointF thing = *eye.pixelOf(object(frame).position, film.size());
        check(light.share > 0.002 && between(QRectF(light.box).center(), thing) < 70.0,
              QStringLiteral("9: the swarm is about the thing at frame %1 (%2 of the picture, %3 px off)").arg(frame).arg(light.share).arg(between(QRectF(light.box).center(), thing)));
    }
}

} // namespace production
