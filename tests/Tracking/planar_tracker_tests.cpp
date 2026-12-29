// Planar Tracker and Corner Pin 2D. The surfaces are a procedural texture on a
// plane that moves by a known homography, so the tracker must find exactly it.

#include "Support/GpuCheck.h"
#include "Support/GraphBuild.h"
#include "Support/StartingTracks.h"

#include "App/Effects/EffectsPanel.h"
#include "App/MainWindow.h"
#include "App/Timeline/TimelineWidget.h"
#include "App/Tracking/PlanarTrackingController.h"
#include "App/Viewer/CornersOverlay.h"
#include "App/Viewer/ImageViewer.h"
#include "App/Viewer/WarpGridOverlay.h"
#include "backend/Effects/Warp/WarpParameters.h"
#include "backend/RenderCore/Device/VulkanContext.h"
#include "backend/Tracking/Analysis/PlanarAnalyzer.h"
#include "backend/Tracking/Keys/PlanarKeyWriter.h"

#include <QAbstractButton>
#include <QApplication>
#include <QDir>
#include <QElapsedTimer>
#include <QImage>
#include <QJsonArray>
#include <QJsonObject>
#include <QPainter>
#include <QPushButton>
#include <QSettings>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>
#include <QThread>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <functional>

using fxtest::add;
using fxtest::chainOf;
using fxtest::check;
using fxtest::contextOf;
using fxtest::GpuCheck;
using fxtest::require;
using fxtest::wire;

namespace {

float unitOf(int x, int y, std::uint32_t seed) {
    std::uint32_t h = static_cast<std::uint32_t>(x) * 374761393U + static_cast<std::uint32_t>(y) * 668265263U + seed * 2246822519U;
    h = (h ^ (h >> 13)) * 1274126177U;
    return static_cast<float>((h ^ (h >> 16)) & 0xFFFFFFU) / 16777215.0F;
}

float noise(double u, double v, double cell, std::uint32_t seed) {
    const double x = std::floor(u / cell);
    const double y = std::floor(v / cell);
    const auto eased = [](double t) { return static_cast<float>(t * t * (3.0 - 2.0 * t)); };
    const float ax = eased(u / cell - x);
    const float ay = eased(v / cell - y);
    const int ix = static_cast<int>(x);
    const int iy = static_cast<int>(y);
    const float top = unitOf(ix, iy, seed) * (1.0F - ax) + unitOf(ix + 1, iy, seed) * ax;
    const float bottom = unitOf(ix, iy + 1, seed) * (1.0F - ax) + unitOf(ix + 1, iy + 1, seed) * ax;
    return top * (1.0F - ay) + bottom * ay;
}

float texture(double u, double v, std::uint32_t seed) {
    return 0.15F + 0.4F * noise(u, v, 0.08, seed) + 0.3F * noise(u, v, 0.031, seed + 1);
}

constexpr int Width = 480;
constexpr int Height = 270;
constexpr double Aspect = static_cast<double>(Width) / Height;
constexpr Corners Surface{0.30F, 0.25F, 0.68F, 0.28F, 0.70F, 0.74F, 0.28F, 0.70F};

// The surface at frame 0 is `Surface`; it turns, tilts and comes closer.
MotionMatrix motionAt(std::int64_t frame) {
    const double t = static_cast<double>(frame);
    MotionParameters p;
    p.tx = 0.10 * std::sin(t * 0.09);
    p.ty = 0.05 * std::sin(t * 0.13);
    p.rotation = 0.35 * t;
    p.scaleX = 1.0 + 0.004 * t;
    p.scaleY = 1.0 + 0.002 * t;
    p.perspectiveX = 0.006 * t;
    p.perspectiveY = -0.004 * t;
    return p.matrix();
}

struct Scene {
    std::int64_t zero = 0; // the frame where the surface is `Surface`
    // What covers the surface: true at a position of a frame.
    std::function<bool(std::int64_t frame, double u, double v)> covered;
    std::function<float(std::int64_t frame)> light = [](std::int64_t) { return 1.0F; };
    // Light that differs from place to place, and the grain of the film.
    std::function<float(std::int64_t frame, double u, double v)> shade;
    float grain = 0.0F;

    Corners cornersAt(std::int64_t frame) const { return *CornerGeometry::moved(Surface, motionAt(frame - zero), Aspect); }
    LumaImage render(std::int64_t frame) const {
        LumaImage image(Width, Height);
        const MotionMatrix back = *motionAt(frame - zero).inverse();
        const MotionMatrix toSquare = *CornerGeometry::homography(Surface, CornerGeometry::WholePicture, Aspect);
        parallelFor(Height, [&](int begin, int end) {
            for (int y = begin; y < end; ++y) {
                for (int x = 0; x < Width; ++x) {
                    const auto [u, v] = pixelToMotion(x + 0.5, y + 0.5, Width, Height);
                    // The background moves on its own.
                    float value = texture(u - 0.004 * static_cast<double>(frame), v, 900);
                    if (const auto at = back.map(u, v)) {
                        const auto square = toSquare.map(at->first, at->second);
                        if (square && std::abs(square->first) <= 0.5 * Aspect && std::abs(square->second) <= 0.5) {
                            value = texture(at->first, at->second, 100) * light(frame);
                        }
                    }
                    if (covered && covered(frame, u, v)) {
                        value = texture(u + 0.02 * static_cast<double>(frame), v, 500);
                    }
                    if (shade) {
                        value *= shade(frame, u, v);
                    }
                    if (grain > 0.0F) { // three uniform numbers: nearly a bell curve
                        const auto seed = static_cast<std::uint32_t>(frame) * 7U + 5000U;
                        value += 2.0F * grain * (unitOf(x, y, seed) + unitOf(x, y, seed + 1U) + unitOf(x, y, seed + 2U) - 1.5F);
                    }
                    image.at(x, y) = value;
                }
            }
        });
        return image;
    }
};

class SceneSource final : public TrackFrameSource {
public:
    explicit SceneSource(Scene scene) : scene_(std::move(scene)) {}
    std::optional<LumaImage> luma(std::int64_t frame) override {
        order.push_back(frame);
        return scene_.render(frame);
    }
    std::int64_t sourceFrameOf(std::int64_t frame) const override { return frame; }
    std::uint64_t identity() const override { return 1; }

    std::vector<std::int64_t> order;

private:
    Scene scene_;
};

PlanarJob jobFor(const Scene& scene, std::int64_t last) {
    PlanarJob job;
    job.lastFrame = last;
    job.reference = scene.zero;
    job.corners = Surface;
    job.settings.analysisHeight = Height;
    return job;
}

// The largest distance of a corner from where it is, in pixels.
double errorAt(const PlanarRunResult& result, const Scene& scene, std::int64_t frame) {
    const Corners expected = scene.cornersAt(frame);
    const Corners& found = result.frames[static_cast<std::size_t>(frame)].corners;
    double worst = 0.0;
    for (std::size_t i = 0; i < 8; i += 2) {
        worst = std::max(worst, std::hypot(static_cast<double>(found[i] - expected[i]) * Width, (found[i + 1] - expected[i + 1]) * Height));
    }
    return worst;
}

double worstError(const PlanarRunResult& result, const Scene& scene) {
    double worst = 0.0;
    for (const PlanarFrame& frame : result.frames) {
        if (frame.followed) {
            worst = std::max(worst, errorAt(result, scene, frame.frame));
        }
    }
    return worst;
}

PlanarRunResult run(const char* name, const PlanarJob& job, const Scene& scene) {
    SceneSource source(scene);
    QElapsedTimer timer;
    timer.start();
    const PlanarRunResult result = runPlanarAnalysis(job, source, nullptr, {});
    const auto frames = static_cast<double>(result.frames.size());
    std::printf("%-26s %3.0f frames, %d lost, worst corner %.3f px, %.1f ms a frame with drawing it\n", name, frames, result.lost,
                worstError(result, scene), static_cast<double>(timer.elapsed()) / frames);
    require(result.frames.size() == static_cast<std::size_t>(job.lastFrame + 1), QStringLiteral("%1: a result for every frame").arg(QLatin1String(name)));
    return result;
}

void testGeometry() {
    const Corners to{0.1F, 0.2F, 0.8F, 0.1F, 0.9F, 0.9F, 0.2F, 0.7F};
    const auto motion = CornerGeometry::homography(Surface, to, Aspect);
    require(motion.has_value(), "two quads have a homography");
    const auto moved = CornerGeometry::moved(Surface, *motion, Aspect);
    double worst = 0.0;
    for (std::size_t i = 0; i < 8; ++i) {
        worst = std::max(worst, static_cast<double>(std::abs((*moved)[i] - to[i])));
    }
    check(worst < 1e-6, "it takes each corner onto its own");
    check(!CornerGeometry::homography(Surface, {0.1F, 0.1F, 0.5F, 0.5F, 0.9F, 0.9F, 0.3F, 0.3F}, Aspect), "a line is no surface");
    check(CornerGeometry::homography(to, to, Aspect)->isIdentity(1e-6), "onto itself: nothing moves");
}

void testReference() {
    Scene scene;
    scene.zero = 14;
    const PlanarJob job = jobFor(scene, 40);
    const PlanarRunResult result = run("against the reference", job, scene);
    check(result.lost == 0 && worstError(result, scene) < 0.2, "all four corners within a fifth of a pixel, both ways");
    check(result.frames[14].corners == Surface && result.frames[14].motion.isIdentity(), "the reference frame is where they were put");
    for (const std::size_t frame : {std::size_t(0), std::size_t(40)}) {
        const PlanarFrame& at = result.frames[frame];
        const auto corners = CornerGeometry::moved(Surface, at.motion, Aspect);
        check(corners && std::abs((*corners)[4] - at.corners[4]) < 1e-5F, "corners and matrix say the same");
    }
    // The end does not know of the way there: no drift.
    check(errorAt(result, scene, 40) < 0.2 && errorAt(result, scene, 0) < 0.2, "no drift at the ends");

    PlanarJob chained = job;
    chained.settings.againstReference = false;
    const PlanarRunResult drifting = run("frame to frame", chained, scene);
    check(drifting.lost == 0 && worstError(drifting, scene) < 1.0, "frame to frame stays within a pixel over 26 frames");

    // Backwards the file is read forwards in blocks.
    SceneSource source(scene);
    runPlanarAnalysis(job, source, nullptr, {});
    const auto back = std::count_if(source.order.begin() + 1, source.order.end(), [&source](const std::int64_t& frame) { return frame < *(&frame - 1); });
    check(back <= 2, QStringLiteral("%1 jumps back while reading").arg(back));
}

void testLight() {
    Scene scene;
    scene.light = [](std::int64_t frame) { return 1.0F - 0.02F * static_cast<float>(frame); };
    const PlanarRunResult result = run("light fades to 40 %", jobFor(scene, 30), scene);
    check(result.lost == 0 && worstError(result, scene) < 0.3, "a change of the light does not move the surface");
}

// A shadow edge that runs over the surface against its motion, a gradient that
// turns around, flicker and strong grain.
void testPrefilter() {
    LumaImage flat(200, 120, 0.4F);
    for (int y = 0; y < flat.height; ++y) {
        for (int x = 0; x < flat.width; ++x) {
            flat.at(x, y) += 0.04F * (unitOf(x, y, 1) + unitOf(x, y, 2) + unitOf(x, y, 3) - 1.5F);
        }
    }
    check(std::abs(LumaFilters::grainOf(flat) - 0.02F) < 0.003F, QStringLiteral("the grain is measured (%1)").arg(LumaFilters::grainOf(flat)));
    // Gain and offset drop out of the filtered picture.
    const Scene plain;
    LumaImage one = plain.render(0);
    LumaImage other = one;
    for (float& value : other.pixels) {
        value = 0.5F * value + 0.2F;
    }
    LumaFilters::apply(LumaFilter::LocalContrast, &one);
    LumaFilters::apply(LumaFilter::LocalContrast, &other);
    float worst = 0.0F;
    double squares = 0.0;
    for (std::size_t i = 0; i < one.pixels.size(); ++i) {
        const float difference = one.pixels[i] - other.pixels[i];
        worst = std::max(worst, std::abs(difference));
        squares += static_cast<double>(difference) * difference;
    }
    // Where there is hardly any detail its spread counts less than the floor.
    check(worst < 0.06F && squares / static_cast<double>(one.pixels.size()) < 0.01 * 0.01, QStringLiteral("half the light and an offset look the same (%1, mean square %2)").arg(worst).arg(squares / static_cast<double>(one.pixels.size())));

    Scene scene;
    scene.grain = 0.03F;
    scene.shade = [](std::int64_t frame, double u, double v) {
        const double t = static_cast<double>(frame);
        const double edge = std::clamp((u - 0.45 + 0.03 * t) / 0.03 + 0.5, 0.0, 1.0); // moves left
        const double flicker = 1.0 + 0.25 * std::sin(t * 2.1);
        return static_cast<float>((1.0 - 0.75 * edge) * flicker * (1.0 + 0.8 * v * std::sin(t * 0.4)));
    };
    PlanarJob job = jobFor(scene, 30);
    const PlanarRunResult without = run("shadow and grain: none", job, scene);
    job.settings.filter = LumaFilter::HighPass;
    const PlanarRunResult high = run("shadow and grain: high-pass", job, scene);
    job.settings.filter = LumaFilter::LocalContrast;
    const PlanarRunResult local = run("shadow and grain: ZNCC", job, scene);
    check(local.lost == 0 && worstError(local, scene) < 1.0, "local contrast follows through shadow, flicker and grain");
    check(high.lost <= without.lost && local.lost <= high.lost, "each filter loses no more than less of it");
    // Without need it costs little precision.
    const PlanarRunResult clean = run("clean picture: ZNCC", [&] {
        PlanarJob clear = jobFor(plain, 20);
        clear.settings.filter = LumaFilter::LocalContrast;
        return clear;
    }(), plain);
    check(clean.lost == 0 && worstError(clean, plain) < 0.25, "a clean picture as exactly as before");
}

void testOcclusion() {
    // A block that passes over the surface: outliers.
    Scene scene;
    scene.covered = [](std::int64_t frame, double u, double v) {
        const double x = -0.6 + 0.04 * static_cast<double>(frame);
        return std::abs(u - x) < 0.11 && std::abs(v) < 0.22;
    };
    const PlanarRunResult crossing = run("something passes over it", jobFor(scene, 30), scene);
    check(crossing.lost == 0 && worstError(crossing, scene) < 0.5, "RANSAC and robust weights ignore what passes over the surface");

    // Two thirds covered all the time by something that stands still: it wins
    // the vote. The mask takes it out.
    scene.covered = [](std::int64_t, double u, double) { return u > -0.10; };
    PlanarJob job = jobFor(scene, 24);
    job.occluder = [&scene](std::int64_t frame, int width, int height) {
        std::vector<float> covered(static_cast<std::size_t>(width) * static_cast<std::size_t>(height));
        for (int y = 0; y < height; ++y) {
            for (int x = 0; x < width; ++x) {
                const auto [u, v] = pixelToMotion(x + 0.5, y + 0.5, width, height);
                covered[static_cast<std::size_t>(y * width + x)] = scene.covered(frame, u - 0.012, v) || scene.covered(frame, u + 0.012, v) ? 1.0F : 0.0F;
            }
        }
        return covered;
    };
    const PlanarRunResult masked = run("two thirds masked", job, scene);
    check(masked.lost == 0 && worstError(masked, scene) < 1.5, "the occluder mask leaves only the surface");

    // Gone for six frames, then back.
    scene.covered = [](std::int64_t frame, double, double) { return frame >= 10 && frame < 16; };
    const PlanarRunResult gone = run("hidden for six frames", jobFor(scene, 30), scene);
    check(gone.lost == 6 && !gone.frames[12].followed && gone.frames[16].followed, "it says where the surface was hidden");
    check(worstError(gone, scene) < 0.3, "and finds it again against the reference");
    check(errorAt(gone, scene, 12) < 4.0, QStringLiteral("between its neighbours meanwhile (%1 px)").arg(errorAt(gone, scene, 12)));
}

void testModelsAndCancel() {
    Scene scene;
    for (int model = 0; model < MotionModelCount; ++model) {
        PlanarJob job = jobFor(scene, 3);
        job.settings.model = static_cast<MotionModel>(model);
        job.settings.minimumConfidence = 0.2F;
        const PlanarRunResult result = run(motionModelId(job.settings.model), job, scene);
        const MotionMatrix& h = result.frames[3].motion;
        const bool flat = std::abs(h.m[6]) < 1e-9 && std::abs(h.m[7]) < 1e-9;
        check(result.lost == 0 && (model == 3 || flat) && (model > 0 || (h.m[0] == 1.0 && h.m[1] == 0.0)),
              QStringLiteral("model %1 keeps to what it can say").arg(model));
    }
    std::atomic<bool> cancel{false};
    SceneSource source(scene);
    const PlanarRunResult part = runPlanarAnalysis(jobFor(scene, 40), source, &cancel, [&cancel](const TrackProgress& progress) {
        cancel = progress.done >= 5;
    });
    check(part.cancelled && part.frames.size() == 5 && part.frames.back().followed, "cancelled: what was followed is there");
    // A flat picture has nothing to follow, and does not fail.
    class Flat final : public TrackFrameSource {
        std::optional<LumaImage> luma(std::int64_t) override { return LumaImage(Width, Height, 0.5F); }
        std::int64_t sourceFrameOf(std::int64_t frame) const override { return frame; }
        std::uint64_t identity() const override { return 2; }
    } flat;
    const PlanarRunResult nothing = runPlanarAnalysis(jobFor(scene, 4), flat, nullptr, {});
    check(nothing.lost == 4 && nothing.frames.back().corners == Surface, "nothing to see: the corners stay");
}

EffectStack trackedStack(int* tracker) {
    Scene scene;
    scene.zero = 4;
    SceneSource source(scene);
    EffectStack stack;
    *tracker = add(stack, "transform.planartracker");
    const int index = stack.indexOfNode(*tracker);
    EffectInstance node = stack.instances()[static_cast<std::size_t>(index)];
    std::copy(Surface.begin(), Surface.end(), node.values.begin() + PlanarValues::Corners);
    PlanarKeyWriter::write(&node, runPlanarAnalysis(jobFor(scene, 9), source, nullptr, {}));
    require(stack.setNodeData(index, node.values, node.animation, nullptr), "keys into the graph");
    return stack;
}

void testNode() {
    int tracker = 0;
    EffectStack stack = trackedStack(&tracker);
    const auto& node = [&]() -> const EffectInstance& { return stack.instances()[static_cast<std::size_t>(stack.indexOfNode(tracker))]; };
    check(PlanarKeyWriter::hasKeys(node()) && node().animation.keyFrames().size() == 10 && node().values[PlanarValues::Reference] == 4.0F,
          "a key for every frame, and the reference frame");
    check(PlanarResult::corners(node().valuesAt(4)) == Surface, "the corners of the reference frame");
    const auto motion = CornerGeometry::homography(Surface, PlanarResult::corners(node().valuesAt(8)), Aspect);
    check(motion && PlanarResult::matrix(node().valuesAt(8)).distance(*motion) < 1e-4, "corners and matrix keys agree");
    check(EffectStack::fromJson(stack.toJson()) == stack, "saved and read again");

    TimelineClip clip;
    clip.sourceStartFrame = 2;
    clip.durationFrames = 6;
    auto job = PlanarTrackingController::jobOf(stack, tracker, clip, 6, {});
    check(job && job->firstFrame == 2 && job->lastFrame == 7 && job->reference == 4 && job->corners == Surface, "again from its reference frame");
    require(PlanarTrackingController::addMask(&stack, tracker) && !PlanarTrackingController::addMask(&stack, tracker), "one occluder mask");
    job = PlanarTrackingController::jobOf(stack, tracker, clip, 6, {});
    require(job && job->occluder, "the job reads the mask");
    const std::vector<float> covered = job->occluder(4, 64, 36);
    check(covered[18 * 64 + 32] > 0.9F && covered[0] < 0.1F, "covered inside the polygon");

    // A pin by link and one by export are the same.
    const auto pinned = [&](bool link) {
        EffectStack graph = stack;
        int pin = 0;
        if (link) {
            pin = add(graph, "transform.cornerpin");
            wire(graph, tracker, pin, EffectPorts::Motion);
        } else {
            require(PlanarTrackingController::exportPin(&graph, tracker), "exported");
            pin = graph.instances().back().nodeId;
            require(graph.remove(graph.indexOfNode(tracker)), "without the tracker");
        }
        wire(graph, EffectStack::MediaIn, pin);
        wire(graph, pin, EffectStack::MediaOut);
        EffectContext context = contextOf(QSize(Width, Height));
        context.sourceFrame = 7;
        return graph.chain(context);
    };
    check(!pinned(true).isEmpty() && pinned(true).passes() == pinned(false).passes(), "link and export pin alike");

    EffectInstance cleared = node();
    PlanarKeyWriter::clear(&cleared);
    check(cleared.animation.isEmpty() && PlanarResult::corners(cleared.values) == Surface && PlanarResult::matrix(cleared.values).isIdentity(),
          "cleared: the corners of the reference frame stay");
}

void testHandles() {
    const ViewerMapping mapping(ViewerTransform{}, QSize(1600, 900), QSize(800, 450));
    CornersOverlay overlay(Surface);
    Corners reported{};
    overlay.setEditHandler([&reported](const Corners& corners) { reported = corners; });
    const QPointF corner = overlay.cornerPosition(2, mapping);
    check(overlay.hitTest(corner + QPointF(3, 2), mapping) == 2 && overlay.hitTest(QPointF(400, 225), mapping) == CornersOverlay::Body &&
              overlay.hitTest(QPointF(5, 5), mapping) == CornersOverlay::None,
          "corners, inside, outside");
    require(overlay.press(corner, mapping, Qt::NoModifier), "a corner can be taken");
    overlay.move(corner + QPointF(80, 45), mapping, Qt::NoModifier);
    overlay.release(corner, mapping);
    check(std::abs(reported[4] - (Surface[4] + 0.1F)) < 1e-4F && std::abs(reported[5] - (Surface[5] + 0.1F)) < 1e-4F && reported[0] == Surface[0],
          "80 px of an 800 px viewer are a tenth of the picture");
    require(overlay.press(QPointF(400, 225), mapping, Qt::NoModifier), "the inside too");
    overlay.move(QPointF(360, 225), mapping, Qt::NoModifier);
    check(std::abs(reported[0] - (Surface[0] - 0.05F)) < 1e-4F && std::abs(reported[6] - (Surface[6] - 0.05F)) < 1e-4F, "it moves all four");
    check(!overlay.press(QPointF(5, 5), mapping, Qt::NoModifier), "outside belongs to the viewer");
    QImage canvas(800, 450, QImage::Format_ARGB32_Premultiplied);
    canvas.fill(Qt::transparent);
    QPainter painter(&canvas);
    overlay.paint(painter, mapping);
    painter.end();
    const QPoint first = overlay.cornerPosition(0, mapping).toPoint() + QPoint(3, 0);
    check(qAlpha(canvas.pixel(first)) > 200, "the handles are drawn");

    WarpGridOverlay grid(WarpMesh::regular(4, 4));
    WarpMesh mesh;
    grid.setEditHandler([&mesh](const WarpMesh& edited) { mesh = edited; });
    const QPointF point = grid.handlePosition({WarpGridOverlay::Handle::Point, 5}, mapping);
    require(grid.press(point, mapping, Qt::NoModifier), "a point of the grid can be taken");
    grid.move(point + QPointF(40, 0), mapping, Qt::NoModifier);
    grid.release(point, mapping);
    const WarpMesh regular = WarpMesh::regular(4, 4);
    check(std::abs(mesh.points[5].x - regular.points[5].x - 0.05F) < 1e-4F && mesh.points[6] == regular.points[6], "it moves alone");
    const QPointF other = grid.handlePosition({WarpGridOverlay::Handle::Point, 6}, mapping);
    grid.press(other, mapping, Qt::ShiftModifier);
    grid.move(other + QPointF(0, 45), mapping, Qt::ShiftModifier);
    grid.release(other, mapping);
    check(grid.isSelected(5) && grid.isSelected(6) && std::abs(mesh.points[5].y - regular.points[5].y - 0.1F) < 1e-4F, "Shift: both move");
    const QPointF handle = grid.handlePosition({WarpGridOverlay::Handle::VBack, 6}, mapping);
    check(grid.hitTest(handle, mapping).handle == WarpGridOverlay::Handle::VBack, "the handles of the last point show");
    const float before = mesh.points[6].vy;
    grid.press(handle, mapping, Qt::NoModifier);
    grid.move(handle + QPointF(0, -9), mapping, Qt::NoModifier);
    check(std::abs(mesh.points[6].vy - before - 0.02F) < 1e-4F, "the opposite handle mirrors it");
}

QImage pictureOf(const QSize& size, const std::function<float(int, int)>& value) {
    QImage image(size, QImage::Format_RGBA32FPx4);
    for (int y = 0; y < size.height(); ++y) {
        auto* p = reinterpret_cast<float*>(image.scanLine(y));
        for (int x = 0; x < size.width(); ++x, p += 4) {
            p[0] = p[1] = value(x, y);
            p[2] = static_cast<float>(x) / static_cast<float>(size.width());
            p[3] = 1.0F;
        }
    }
    return image;
}

const float* at(const QImage& image, int x, int y) { return reinterpret_cast<const float*>(image.constScanLine(y)) + x * 4; }

using Values = std::vector<std::pair<const char*, float>>;

Values toCorners(const Corners& corners, Values more = {}) {
    static constexpr const char* Names[] = {"to0X", "to0Y", "to1X", "to1Y", "to2X", "to2Y", "to3X", "to3Y"};
    for (std::size_t i = 0; i < 8; ++i) {
        more.emplace_back(Names[i], corners[i]);
    }
    return more;
}

EffectStack pinGraph(const Values& values) {
    EffectStack stack;
    const int pin = add(stack, "transform.cornerpin", values);
    wire(stack, EffectStack::MediaIn, pin);
    wire(stack, pin, EffectStack::MediaOut);
    return stack;
}

// The pin travels `distance` (a share of the width) per frame to the right.
EffectStack movingPin(float distance, const Values& values) {
    EffectStack stack = pinGraph(values);
    for (int corner = 0; corner < 4; ++corner) {
        const int index = CornerPinValues::To + corner * 2;
        const float x = stack.instances().front().values[static_cast<std::size_t>(index)];
        stack.toggleKey(0, index, 0);
        stack.editValue(0, index, x + distance * 48.0F, 48, true);
        stack.editValue(0, index, x, 0, true);
    }
    return stack;
}

void testPin() {
    const QSize size(240, 136);
    const Corners to{0.2F, 0.1F, 0.8F, 0.25F, 0.75F, 0.8F, 0.1F, 0.9F};
    const QImage smooth = pictureOf(size, [](int x, int y) { return 0.5F + 0.4F * std::sin(0.03F * static_cast<float>(x) + 0.05F * static_cast<float>(y)); });
    const QImage placed = chainOf(pinGraph(toCorners(to)), size).applyReference(smooth);
    const MotionMatrix back = *CornerGeometry::homography(to, CornerGeometry::WholePicture, 240.0 / 136.0);
    float worst = 0.0F;
    for (int y = 0; y < size.height(); y += 3) {
        for (int x = 0; x < size.width(); x += 3) {
            const auto [u, v] = pixelToMotion(x + 0.5, y + 0.5, size.width(), size.height());
            const auto source = back.map(u, v);
            const auto [sx, sy] = motionToPixel(source->first, source->second, size.width(), size.height());
            if (sx > 4.0 && sy > 4.0 && sx < size.width() - 4.0 && sy < size.height() - 4.0) {
                const float expected = 0.5F + 0.4F * std::sin(0.03F * static_cast<float>(sx - 0.5) + 0.05F * static_cast<float>(sy - 0.5));
                worst = std::max(worst, std::abs(at(placed, x, y)[0] - expected));
            }
        }
    }
    check(worst < 0.004F, QStringLiteral("the picture lies between the corners (%1)").arg(worst));
    check(at(placed, 2, 2)[3] == 0.0F && at(placed, 120, 68)[3] > 0.999F, "and only there");
    check(chainOf(pinGraph({}), size).isEmpty(), "corners on the picture's own: nothing to do");
    const QImage inverted = chainOf(pinGraph(toCorners(to, {{"invert", 1.0F}})), size).applyReference(placed);
    check(std::abs(at(inverted, 120, 68)[0] - at(smooth, 120, 68)[0]) < 0.01F, "Invert brings it back");
}

// A fine pattern that lies far away or flat on the ground must turn grey, not
// into moiré.
void testAliasing() {
    const QSize size(512, 512);
    const QImage checker = pictureOf(size, [](int x, int y) { return ((x / 2 + y / 2) & 1) != 0 ? 1.0F : 0.0F; });
    const auto spread = [&](const Corners& to, const QRect& where, float filter) {
        const QImage placed = chainOf(pinGraph(toCorners(to, {{"filter", filter}})), size).applyReference(checker);
        double sum = 0.0;
        double squares = 0.0;
        double n = 0.0;
        for (int y = where.top(); y <= where.bottom(); ++y) {
            for (int x = where.left(); x <= where.right(); ++x) {
                const double value = at(placed, x, y)[0];
                sum += value;
                squares += value * value;
                n += 1.0;
            }
        }
        check(std::abs(sum / n - 0.5) < 0.03, "the mean stays");
        return std::sqrt(std::max(0.0, squares / n - sum / n * (sum / n)));
    };
    const Corners small{0.45F, 0.45F, 0.55F, 0.45F, 0.55F, 0.55F, 0.45F, 0.55F};
    const Corners ground{0.35F, 0.5F, 0.65F, 0.5F, 1.4F, 0.9F, -0.4F, 0.9F};
    const double far = spread(small, QRect(236, 236, 40, 40), 0.0F);
    const double flat = spread(ground, QRect(200, 262, 110, 20), 0.0F);
    check(far < 0.03 && flat < 0.08, QStringLiteral("a fine pattern far away is even (%1, %2)").arg(far).arg(flat));
    std::printf("aliasing: spread %.4f small, %.4f flat on the ground (0.5 = all of it)\n", far, flat);
}

void testMotionBlur() {
    const QSize size(400, 200);
    const QImage white = pictureOf(size, [](int, int) { return 1.0F; });
    const Corners box{0.2F, 0.2F, 0.5F, 0.2F, 0.5F, 0.8F, 0.2F, 0.8F};
    const auto shown = [&](float distance, float shutter, float samples) {
        const EffectStack stack = movingPin(distance, toCorners(box, {{"motionBlur", 1.0F}, {"shutter", shutter}, {"samples", samples}}));
        EffectContext context = contextOf(size);
        context.sourceFrame = 10;
        return stack.chain(context).applyReference(white);
    };
    // How wide the left edge is, from the pixels that are neither in nor out.
    const auto edge = [&](const QImage& image) {
        int width = 0;
        int x = 0;
        while (x < size.width() - 1 && at(image, x, 100)[3] < 0.01F) {
            ++x;
        }
        for (; x < size.width() && at(image, x, 100)[3] < 0.98F; ++x) {
            const float alpha = at(image, x, 100)[3];
            width += alpha > 0.02F && alpha < 0.98F ? 1 : 0;
        }
        return width;
    };
    // How far it goes from half a frame before to half a frame after: keys ease.
    const EffectStack moving = movingPin(0.05F, toCorners(box));
    const auto toX = [&moving](std::int64_t frame) { return moving.instances().front().valuesAt(frame)[CornerPinValues::To + 2]; };
    const float way = 0.5F * (toX(11) - toX(9)) * static_cast<float>(size.width());
    const int sharp = edge(shown(0.05F, 0.0F, 16.0F));
    const int half = edge(shown(0.05F, 180.0F, 16.0F));
    const int full = edge(shown(0.05F, 360.0F, 16.0F));
    check(way > 15.0F && sharp <= 3 && std::abs(static_cast<float>(half) - 0.5F * way) <= 2.0F && std::abs(static_cast<float>(full) - way) <= 2.0F,
          QStringLiteral("%1 px a frame: the edge is %2 / %3 / %4 px wide at 0, 180 and 360 degrees").arg(way).arg(sharp).arg(half).arg(full));
    check(edge(shown(0.0F, 360.0F, 8.0F)) <= 3, "what stands still stays sharp");
}

void testGpu() {
    GpuCheck gpu(pictureOf(QSize(301, 167), [](int x, int y) {
        return 0.4F + 0.5F * std::sin(0.21F * static_cast<float>(x)) * std::cos(0.17F * static_cast<float>(y)) + (x % 37 == 0 ? 4.0F : 0.0F);
    }));
    const QSize size = gpu.picture().size();
    const Corners close{-0.1F, 0.1F, 0.9F, -0.2F, 1.2F, 1.1F, 0.2F, 0.8F};
    const Corners far{0.4F, 0.3F, 0.6F, 0.35F, 0.58F, 0.6F, 0.43F, 0.55F};
    const Corners ground{0.35F, 0.5F, 0.65F, 0.5F, 1.4F, 0.9F, -0.4F, 0.9F};
    for (const auto& [name, corners] : {std::pair{"close", close}, std::pair{"far", far}, std::pair{"ground", ground}}) {
        for (const float filter : {0.0F, 1.0F, 2.0F}) {
            gpu.compare(qPrintable(QStringLiteral("pin %1 filter %2").arg(QLatin1String(name)).arg(filter)),
                        chainOf(pinGraph(toCorners(corners, {{"filter", filter}})), size));
        }
        EffectContext context = contextOf(size);
        context.sourceFrame = 5;
        gpu.compare(qPrintable(QStringLiteral("pin %1 in motion").arg(QLatin1String(name))),
                    movingPin(0.03F, toCorners(corners, {{"motionBlur", 1.0F}, {"samples", 16.0F}})).chain(context));
    }
    // What it costs at UHD.
    const QSize uhd(3840, 2160);
    GpuCheck large(pictureOf(uhd, [](int x, int y) { return static_cast<float>((x ^ y) & 255) / 255.0F; }));
    for (const float blur : {0.0F, 1.0F}) {
        ExportComposition frame;
        frame.primary = {nullptr, large.picture()};
        large.render(frame, uhd);
        QElapsedTimer timer;
        timer.start();
        large.render(frame, uhd);
        const qint64 plain = timer.elapsed();
        EffectContext context = contextOf(uhd);
        context.sourceFrame = 5;
        frame.composition.primary.effects = movingPin(0.01F, toCorners(ground, {{"motionBlur", blur}, {"samples", 16.0F}})).chain(context);
        large.render(frame, uhd);
        timer.restart();
        large.render(frame, uhd);
        std::printf("UHD pin, %s: %lld ms with upload and download (%lld ms without the node)\n", blur > 0.0F ? "16 samples" : "one sample",
                    static_cast<long long>(timer.elapsed()), static_cast<long long>(plain));
    }
}

template <typename T>
T* descendant(QWidget& root) {
    for (QWidget* widget : root.findChildren<QWidget*>()) {
        if (auto* match = dynamic_cast<T*>(widget)) {
            return match;
        }
    }
    require(false, "a part of the main window is missing");
    return nullptr;
}

// The way of the user: a sequence on the timeline, the corners placed with the
// mouse, Track, the keys, a Corner Pin and a Grid Warp beside it.
void testMainWindow(const QDir& directory) {
    Scene scene;
    constexpr int Frames = 12;
    for (int frame = 0; frame < Frames; ++frame) {
        const LumaImage luma = scene.render(frame);
        QImage image(Width, Height, QImage::Format_Grayscale8);
        for (int y = 0; y < Height; ++y) {
            for (int x = 0; x < Width; ++x) {
                image.scanLine(y)[x] = static_cast<uchar>(std::clamp(luma.at(x, y) * 255.0F, 0.0F, 255.0F));
            }
        }
        require(image.convertToFormat(QImage::Format_RGB32).save(directory.filePath(QStringLiteral("wall.%1.png").arg(1001 + frame))), "a picture");
    }
    const QString source = directory.filePath(QStringLiteral("wall.%04d.png"));
    MainWindow window;
    window.resize(1400, 900);
    window.show();
    auto* timeline = descendant<TimelineWidget>(window);
    auto* effects = descendant<EffectsPanel>(window);
    window.importMediaPaths({source});
    QString error;
    require(timeline->loadClips(QJsonArray{QJsonObject{{QStringLiteral("source"), source},
                                                       {QStringLiteral("trackId"), fxtest::FirstVideoTrack},
                                                       {QStringLiteral("startFrame"), 0},
                                                       {QStringLiteral("durationFrames"), Frames},
                                                       {QStringLiteral("sourceStartFrame"), 0},
                                                       {QStringLiteral("sourceRate"), QStringLiteral("24")},
                                                       {QStringLiteral("sourceFrameCount"), Frames}}},
                                &error),
            error);
    timeline->seekToFrame(0);
    window.findChild<QAbstractButton*>(QStringLiteral("page_effects"))->click();
    QTest::qWait(100);
    const auto clipStack = [&] { return *timeline->clips().front().effects; };
    require(effects->addModule(QStringLiteral("transform.planartracker"), {40, 40}) == 0, "a Planar Tracker");
    effects->selectNode(0);
    QCoreApplication::processEvents();
    // Its panel, and its handles over the picture.
    auto* analyze = window.findChild<QPushButton*>(QStringLiteral("planarAnalyze"));
    require(analyze && analyze->isVisibleTo(effects), "the tools of the tracker");
    ImageViewer* viewer = nullptr;
    for (QWidget* widget : window.findChildren<QWidget*>()) {
        auto* candidate = dynamic_cast<ImageViewer*>(widget);
        viewer = candidate && std::dynamic_pointer_cast<CornersOverlay>(candidate->overlay()) ? candidate : viewer;
    }
    require(viewer != nullptr, "the corners lie over the picture");
    const auto overlay = std::dynamic_pointer_cast<CornersOverlay>(viewer->overlay());
    const ViewerMapping mapping(ViewerTransform{}, QSize(Width, Height), QSize(960, 540));
    for (int corner = 0; corner < 4; ++corner) {
        const QPointF from = overlay->cornerPosition(corner, mapping);
        const QPointF to(Surface[static_cast<std::size_t>(corner) * 2] * 960.0F, Surface[static_cast<std::size_t>(corner) * 2 + 1] * 540.0F);
        require(overlay->press(from, mapping, Qt::NoModifier), "a corner is taken");
        overlay->move(to, mapping, Qt::NoModifier);
        overlay->release(to, mapping);
    }
    const Corners placed = PlanarResult::corners(clipStack().instances()[0].values);
    check(std::equal(placed.begin(), placed.end(), Surface.begin(), [](float a, float b) { return std::abs(a - b) < 1e-3F; }) &&
              clipStack().instances()[0].values[PlanarValues::Reference] == 0.0F,
          "dragged corners are values of the node, at this frame");
    analyze->click();
    QElapsedTimer turn;
    double longest = 0.0;
    QElapsedTimer whole;
    whole.start();
    while (whole.elapsed() < 30000 && !PlanarKeyWriter::hasKeys(clipStack().instances()[0])) {
        turn.start();
        QCoreApplication::processEvents(QEventLoop::AllEvents, 5);
        longest = std::max(longest, static_cast<double>(turn.nsecsElapsed()) / 1e6);
        QThread::msleep(1);
    }
    require(PlanarKeyWriter::hasKeys(clipStack().instances()[0]), "keys after the analysis");
    std::printf("main window: %d frames tracked in %lld ms, longest event turn %.1f ms\n", Frames, static_cast<long long>(whole.elapsed()), longest);
    const Corners found = PlanarResult::corners(clipStack().instances()[0].valuesAt(Frames - 1));
    const Corners expected = scene.cornersAt(Frames - 1);
    double worst = 0.0;
    for (std::size_t i = 0; i < 8; ++i) {
        worst = std::max(worst, static_cast<double>(std::abs(found[i] - expected[i])) * (i % 2 == 0 ? Width : Height));
    }
    check(worst < 0.6, QStringLiteral("the surface at the last frame (%1 px off)").arg(worst));
    timeline->seekToFrame(Frames - 1);
    QCoreApplication::processEvents();
    const QPointF shown = overlay->cornerPosition(2, mapping);
    check(viewer->overlay() == overlay && std::hypot(shown.x() - found[4] * 960.0, shown.y() - found[5] * 540.0) < 0.1, "the handles follow the keys");

    window.findChild<QPushButton*>(QStringLiteral("planarExport"))->click();
    QCoreApplication::processEvents();
    require(clipStack().size() == 2 && clipStack().instances()[1].effectId == QLatin1String("transform.cornerpin"), "the button makes a Corner Pin");
    effects->selectNode(1);
    QCoreApplication::processEvents();
    check(!analyze->isVisibleTo(effects) && std::dynamic_pointer_cast<CornersOverlay>(viewer->overlay()), "a Corner Pin has handles, not the tools");

    require(effects->addModule(QStringLiteral("transform.gridwarp"), {200, 40}) == 2, "a Grid Warp");
    effects->selectNode(2);
    QCoreApplication::processEvents();
    const auto grid = std::dynamic_pointer_cast<WarpGridOverlay>(viewer->overlay());
    require(grid != nullptr, "its grid lies over the picture");
    const QPointF point = grid->handlePosition({WarpGridOverlay::Handle::Point, 5}, mapping);
    grid->press(point, mapping, Qt::NoModifier);
    grid->move(point + QPointF(48, 0), mapping, Qt::NoModifier);
    grid->release(point, mapping);
    const EffectInstance warped = clipStack().instances()[2];
    require(warped.grid != nullptr, "the node has a grid of its own");
    const WarpMesh before = WarpGrid(warped.grid->columns(), warped.grid->rows()).destination(0);
    check(std::abs(warped.grid->destination(0).points[5].x - before.points[5].x - 0.05F) < 1e-3F, "a dragged point is in the clip");
    window.findChild<QAbstractButton*>(QStringLiteral("page_edit"))->click();
    QCoreApplication::processEvents();
    check(!viewer->overlay(), "handles belong to the Effects page");
}

} // namespace

int main(int argc, char* argv[]) {
    // Settings of the test never touch the user's.
    QStandardPaths::setTestModeEnabled(true);
    QApplication application(argc, argv);
    QTemporaryDir directory;
    QSettings::setDefaultFormat(QSettings::IniFormat);
    QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, directory.path());
    testGeometry();
    testReference();
    testLight();
    testPrefilter();
    testOcclusion();
    testModelsAndCancel();
    testNode();
    testHandles();
    testPin();
    testAliasing();
    testMotionBlur();
    testMainWindow(QDir(directory.path()));
    QString error;
    if (VulkanContext::shared(&error)) {
        testGpu();
    } else {
        std::printf("the GPU part is skipped: %s\n", qPrintable(error));
    }
    return fxtest::finish("planar_tracker_tests");
}
