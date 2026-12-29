// Global motion tracker: data model, robust core, cache, keys and markers,
// the Transform / Merge motion path in the effect graph, project form, and
// the analysis of a real (FFV1) file at matching and differing frame rates.
//
// Synthetic scenes are rendered from a procedural texture in motion space
// (picture heights from the centre, y down): frame f shows the texture
// moved by a known motion M(f), so the tracker must recover M(f).

#include "App/Timeline/TimelineMarkerJson.h"
#include "App/Timeline/TimelineModel.h"
#include "App/Tracking/TrackerOverlay.h"
#include "App/Tracking/TrackerResults.h"
#include "Support/TestCheck.h"
#include "Support/StartingTracks.h"
#include "backend/Effects/Catalog/EffectCatalog.h"
#include "backend/Effects/Stack/EffectChain.h"
#include "backend/Effects/Stack/EffectStack.h"
#include "backend/Export/Encode/FFmpegVideoEncoder.h"
#include "backend/Export/Format/ExportFormat.h"
#include "backend/Tracking/Analysis/LumaFrameReader.h"
#include "backend/Tracking/Analysis/PrefetchFrameSource.h"
#include "backend/Tracking/Analysis/TrackAnalyzer.h"
#include "backend/Concurrency/Parallel.h"
#include "backend/Tracking/Estimate/RobustMotionFit.h"
#include "backend/Tracking/Keys/TrackKeyWriter.h"
#include "backend/Tracking/Model/MotionMatrix.h"
#include "backend/Tracking/Model/MotionTrack.h"
#include "backend/Tracking/Model/TrackerParameters.h"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/display.h>
}

#include <QColor>
#include <QDir>
#include <QGuiApplication>
#include <QImage>
#include <QJsonDocument>
#include <QTemporaryDir>

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <functional>
#include <random>
#include <thread>

using fxtest::check;
using fxtest::require;

namespace {

constexpr int Width = 320;
constexpr int Height = 180;

// --- synthetic scenes ------------------------------------------------------

float hashUnit(int x, int y, std::uint32_t seed) {
    std::uint32_t h = static_cast<std::uint32_t>(x) * 374761393U +
                      static_cast<std::uint32_t>(y) * 668265263U + seed * 2246822519U;
    h = (h ^ (h >> 13)) * 1274126177U;
    h ^= h >> 16;
    return static_cast<float>(h & 0xFFFFFFU) / 16777215.0F;
}

float valueNoise(double u, double v, double cell, std::uint32_t seed) {
    const double x = u / cell;
    const double y = v / cell;
    const double fx = std::floor(x);
    const double fy = std::floor(y);
    const int ix = static_cast<int>(fx);
    const int iy = static_cast<int>(fy);
    double ax = x - fx;
    double ay = y - fy;
    ax = ax * ax * (3.0 - 2.0 * ax);
    ay = ay * ay * (3.0 - 2.0 * ay);
    const double a = hashUnit(ix, iy, seed);
    const double b = hashUnit(ix + 1, iy, seed);
    const double c = hashUnit(ix, iy + 1, seed);
    const double d = hashUnit(ix + 1, iy + 1, seed);
    return static_cast<float>((a + (b - a) * ax) * (1.0 - ay) + (c + (d - c) * ax) * ay);
}

float texture(double u, double v, std::uint32_t seed) {
    return 0.15F + 0.40F * valueNoise(u, v, 0.07, seed) + 0.28F * valueNoise(u, v, 0.03, seed + 1) +
           0.12F * valueNoise(u, v, 0.013, seed + 2);
}

struct Scene {
    // Reference (frame 0) -> frame f, motion space.
    std::function<MotionMatrix(std::int64_t)> motion = [](std::int64_t) {
        return MotionMatrix::identity();
    };
    std::int64_t cutAt = -1; // from here on another texture
    std::int64_t darkFirst = -1;
    std::int64_t darkLast = -2;
    bool foreground = false; // a square that moves on its own
    float gain = 1.0F;

    float value(std::int64_t frame, double u, double v) const {
        if (foreground) {
            const double cx = -0.35 + 0.03 * static_cast<double>(frame);
            const double cy = 0.05 - 0.02 * static_cast<double>(frame);
            if (std::abs(u - cx) < 0.2 && std::abs(v - cy) < 0.2) {
                return texture(u - cx, v - cy, 900) * gain;
            }
        }
        const std::optional<MotionMatrix> inverse = motion(frame).inverse();
        const auto source = inverse->map(u, v);
        const std::uint32_t seed = cutAt >= 0 && frame >= cutAt ? 500 : 100;
        float value = texture(source->first, source->second, seed) * gain;
        if (frame >= darkFirst && frame <= darkLast) {
            value *= 0.03F;
        }
        return value;
    }

    LumaImage render(std::int64_t frame, int width = Width, int height = Height) const {
        LumaImage image(width, height);
        for (int y = 0; y < height; ++y) {
            for (int x = 0; x < width; ++x) {
                const auto [u, v] = pixelToMotion(x + 0.5, y + 0.5, width, height);
                image.at(x, y) = value(frame, u, v);
            }
        }
        return image;
    }
};

class SyntheticSource final : public TrackFrameSource {
public:
    explicit SyntheticSource(Scene scene, std::uint64_t identity = 0x1234)
        : scene_(std::move(scene)), identity_(identity) {}
    // Timeline frame -> source frame (a different timeline rate).
    std::function<std::int64_t(std::int64_t)> map = [](std::int64_t frame) { return frame; };
    int reads = 0;

    std::optional<LumaImage> luma(std::int64_t frame) override {
        ++reads;
        return scene_.render(map(frame));
    }
    std::int64_t sourceFrameOf(std::int64_t frame) const override { return map(frame); }
    std::uint64_t identity() const override { return identity_; }
    const Scene& scene() const { return scene_; }

private:
    Scene scene_;
    std::uint64_t identity_;
};

TrackJob makeJob(std::int64_t frames, MotionModel model) {
    TrackJob job;
    job.firstFrame = 0;
    job.lastFrame = frames - 1;
    job.rate = FrameRate(24, 1);
    job.settings.model = model;
    job.settings.analysisHeight = 0;
    job.referenceFrame = 0;
    return job;
}

TrackRunResult run(const TrackJob& job, TrackFrameSource& source, float minimumConfidence = 0.3F) {
    return runTrackAnalysis(job, source, nullptr, {}, minimumConfidence);
}

// Largest distance (analysis pixels) between where two motions put the
// corners of a box over most of the picture.
double cornerError(const MotionMatrix& a, const MotionMatrix& b) {
    double worst = 0.0;
    for (const double u : {-0.6, 0.6}) {
        for (const double v : {-0.35, 0.35}) {
            const auto pa = a.map(u, v);
            const auto pb = b.map(u, v);
            if (!pa || !pb) {
                return 1e9;
            }
            worst = std::max(worst, std::hypot(pa->first - pb->first, pa->second - pb->second));
        }
    }
    return worst * Height;
}

double trackError(const MotionTrack& track, const Scene& scene, std::int64_t frames,
                  const std::function<std::int64_t(std::int64_t)>& map = {}) {
    double worst = 0.0;
    for (std::int64_t frame = 0; frame < frames; ++frame) {
        const std::int64_t shown = map ? map(frame) : frame;
        worst = std::max(worst, cornerError(track.absoluteAt(frame), scene.motion(shown)));
    }
    return worst;
}

MotionMatrix params(double tx, double ty, double rotation = 0.0, double sx = 1.0, double sy = 1.0,
                    double shear = 0.0, double px = 0.0, double py = 0.0) {
    MotionParameters p;
    p.tx = tx;
    p.ty = ty;
    p.rotation = rotation;
    p.scaleX = sx;
    p.scaleY = sy;
    p.shear = shear;
    p.perspectiveX = px;
    p.perspectiveY = py;
    return p.matrix();
}

const float* pixel(const QImage& image, int x, int y) {
    return reinterpret_cast<const float*>(image.constScanLine(y)) + x * 4;
}

bool near(float a, float b, float tolerance = 1e-3F) {
    return std::abs(a - b) <= tolerance;
}

QImage ramp(int width, int height) {
    QImage image(width, height, QImage::Format_RGBA32FPx4);
    for (int y = 0; y < height; ++y) {
        auto* p = reinterpret_cast<float*>(image.scanLine(y));
        for (int x = 0; x < width; ++x) {
            p[x * 4] = static_cast<float>(x) / static_cast<float>(width);
            p[x * 4 + 1] = static_cast<float>(y) / static_cast<float>(height);
            p[x * 4 + 2] = 0.25F;
            p[x * 4 + 3] = 1.0F;
        }
    }
    return image;
}

int addNode(EffectStack& stack, const QString& id, std::vector<float> values = {}) {
    const EffectDefinition* definition = EffectCatalog::instance().find(id);
    require(definition != nullptr, QStringLiteral("Unknown effect %1.").arg(id));
    EffectInstance instance;
    instance.effectId = id;
    instance.values = definition->normalizedValues(values);
    const int index = stack.addUnconnected(std::move(instance));
    return stack.instances()[static_cast<std::size_t>(index)].nodeId;
}

void setValue(EffectStack& stack, int nodeId, int valueIndex, float value) {
    const int index = stack.indexOfNode(nodeId);
    std::vector<float> values = stack.instances()[static_cast<std::size_t>(index)].values;
    values[static_cast<std::size_t>(valueIndex)] = value;
    stack.setValues(index, values);
}

int countTransformPasses(const EffectChain& chain) {
    int count = 0;
    for (const EffectPass& pass : chain.passes()) {
        count += pass.kernel == EffectKernel::Transform ? 1 : 0;
    }
    return count;
}

// --- Stage 1: data model ----------------------------------------------------

void testMatrices() {
    std::mt19937 random(7);
    std::uniform_real_distribution<double> unit(-1.0, 1.0);
    for (int i = 0; i < 200; ++i) {
        MotionParameters p;
        p.tx = 0.3 * unit(random);
        p.ty = 0.3 * unit(random);
        p.rotation = 170.0 * unit(random);
        p.scaleX = 1.0 + 0.5 * unit(random);
        p.scaleY = 1.0 + 0.5 * unit(random);
        p.shear = 0.3 * unit(random);
        p.perspectiveX = 0.2 * unit(random);
        p.perspectiveY = 0.2 * unit(random);
        const MotionParameters back = MotionParameters::fromMatrix(p.matrix());
        for (int k = 0; k < MotionParameters::Count; ++k) {
            require(std::abs(back.at(k) - p.at(k)) < 1e-9,
                    QStringLiteral("Parameters must round-trip through the matrix (%1).").arg(k));
        }
        const MotionMatrix m = p.matrix();
        require((*m.inverse() * m).isIdentity(1e-9), "inverse() must invert.");
    }
    MotionParameters p;
    p.tx = 0.2;
    p.rotation = 30.0;
    p.scaleX = p.scaleY = 2.0;
    require(p.scaled(0.0).matrix().isIdentity(1e-12) && p.scaled(1.0) == p,
            "scaled(0) must be the identity and scaled(1) the motion.");
    require(std::abs(p.scaled(0.5).rotation - 15.0) < 1e-12 &&
                std::abs(p.scaled(0.5).scaleX - 1.5) < 1e-12,
            "scaled(0.5) must be half of the motion.");
    MotionParameters shearPersp = p;
    shearPersp.shear = 0.2;
    shearPersp.scaleY = 3.0;
    shearPersp.perspectiveX = 0.1;
    const MotionParameters trs = shearPersp.restricted(MotionModel::TRS);
    require(trs.shear == 0.0 && trs.perspectiveX == 0.0 && trs.scaleX == trs.scaleY,
            "TRS must drop shear, perspective and non-uniform scale.");
    const MotionParameters translation = shearPersp.restricted(MotionModel::Translation);
    require(translation.rotation == 0.0 && translation.scaleX == 1.0 && translation.tx == 0.2,
            "Translation must keep only the shift.");
    // Motion space round trip.
    const auto [u, v] = pixelToMotion(10.0, 20.0, 1920.0, 1080.0);
    const auto [x, y] = motionToPixel(u, v, 1920.0, 1080.0);
    require(std::abs(x - 10.0) < 1e-9 && std::abs(y - 20.0) < 1e-9, "Motion space must round-trip.");
    std::printf("matrices: compose / decompose / restrict ok\n");
}

void testTrackModel() {
    // resolve(): a gap is interpolated, a cut holds, accumulation runs both
    // ways from the reference frame.
    MotionTrack track;
    track.rate = FrameRate(25, 1);
    track.referenceFrame = 3;
    for (int f = 0; f < 10; ++f) {
        TrackSample sample;
        sample.frame = f;
        sample.flags = TrackFlags::Measured | (f == 0 ? TrackFlags::First : 0U);
        sample.confidence = 1.0F;
        sample.delta = f == 0 ? MotionMatrix::identity() : MotionMatrix::translation(0.01, 0.0);
        track.samples.push_back(sample);
    }
    track.samples[5].confidence = 0.05F; // untrusted: interpolated
    track.samples[5].delta = MotionMatrix::translation(0.5, 0.5);
    track.samples[8].flags |= TrackFlags::SceneCut;
    track.samples[8].confidence = 0.0F;
    track.resolve(0.3F);
    require(track.absoluteAt(3).isIdentity(1e-12), "The reference frame must be the identity.");
    require(std::abs(track.absoluteAt(0).m[2] + 0.03) < 1e-12,
            "Frames before the reference must accumulate the inverse motion.");
    require(std::abs(track.absoluteAt(6).m[2] - 0.03) < 1e-12 &&
                track.samples[5].has(TrackFlags::Interpolated),
            "A low-confidence pair must be interpolated between its neighbours.");
    require(std::abs(track.absoluteAt(8).m[2] - track.absoluteAt(7).m[2]) < 1e-12,
            "A scene cut must hold the motion.");
    require(std::abs(track.absoluteAt(42).m[2] - track.absoluteAt(9).m[2]) < 1e-12,
            "Outside the range the motion must hold.");

    // Project form.
    for (TrackSample& sample : track.samples) {
        sample.key = 0xABCDEF0123456789ULL + static_cast<std::uint64_t>(sample.frame);
    }
    track.source = QStringLiteral("clip.mov");
    track.aspect = 2.39;
    const MotionTrack loaded = MotionTrack::fromJson(
        QJsonDocument::fromJson(QJsonDocument(track.toJson()).toJson()).object());
    require(loaded.samples.size() == track.samples.size() && loaded.rate == track.rate &&
                loaded.referenceFrame == 3 && loaded.aspect == 2.39 &&
                loaded.samples[7].key == track.samples[7].key &&
                loaded.samples[8].flags == (track.samples[8].flags & ~TrackFlags::Resolved) &&
                loaded.samples[4].delta.distance(track.samples[4].delta) < 1e-12,
            "A track must survive its JSON form (keys, flags, motion).");

    // Rate change: frames move to the new grid, keys are invalidated.
    MotionTrack moved = track;
    moved.rescale(FrameRate(25, 1), FrameRate(50, 1));
    require(moved.rate == FrameRate(50, 1) && moved.samples.back().frame == 18 &&
                moved.samples.back().key == 0,
            "rescale() must move the samples to the new rate and drop their keys.");
    std::printf("track model: resolve, JSON, rescale ok\n");
}

// --- Stage 2: robust core ---------------------------------------------------

void testRobustFit() {
    const MotionMatrix truths[] = {
        MotionMatrix::translation(0.031, -0.012),
        params(0.02, 0.01, 3.0, 1.04, 1.04),
        params(0.02, -0.01, -2.0, 1.05, 0.97, 0.04),
        params(0.01, 0.02, 2.0, 1.02, 0.99, 0.02, 0.15, -0.1),
    };
    for (int model = 0; model < MotionModelCount; ++model) {
        std::mt19937 random(11 + model);
        std::uniform_real_distribution<double> position(-0.8, 0.8);
        std::normal_distribution<double> noise(0.0, 0.0004);
        std::vector<Correspondence> points;
        for (int i = 0; i < 300; ++i) {
            Correspondence c;
            c.x0 = position(random);
            c.y0 = position(random) * 0.56;
            if (i % 10 < 3) { // 30% outliers
                c.x1 = position(random);
                c.y1 = position(random) * 0.56;
            } else {
                const auto mapped = truths[model].map(c.x0, c.y0);
                c.x1 = mapped->first + noise(random);
                c.y1 = mapped->second + noise(random);
            }
            points.push_back(c);
        }
        RobustFitSettings settings;
        settings.model = static_cast<MotionModel>(model);
        settings.threshold = 0.004;
        const RobustFitResult fit = fitMotion(points, settings);
        const double error = cornerError(fit.motion, truths[model]);
        require(fit.ok && error < 0.25 && fit.inliers >= 200 && fit.inliers <= 215,
                QStringLiteral("RANSAC + Huber must recover %1 from 30%% outliers (error %2 px, "
                               "%3 inliers).")
                    .arg(QString::fromLatin1(motionModelId(settings.model)))
                    .arg(error)
                    .arg(fit.inliers));
    }
    std::printf("robust fit: translation / TRS / affine / perspective with 30%% outliers ok\n");
}

void expectTrack(const char* name, const Scene& scene, std::int64_t frames, MotionModel model,
                 double tolerancePx) {
    SyntheticSource source(scene);
    const auto start = std::chrono::steady_clock::now();
    const TrackRunResult result = run(makeJob(frames, model), source);
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() -
                                                                start)
                          .count();
    const double error = trackError(result.track, scene, frames);
    float lowest = 1.0F;
    for (const TrackSample& sample : result.track.samples) {
        lowest = std::min(lowest, sample.confidence);
    }
    std::printf("  %-24s max error %.3f px over %lld frames, lowest confidence %.2f, %.1f ms/frame\n",
                name, error, static_cast<long long>(frames), lowest,
                ms / static_cast<double>(frames));
    require(error < tolerancePx,
            QStringLiteral("%1: the tracked motion is off by %2 px.").arg(QLatin1String(name)).arg(error));
    require(lowest > 0.5F, QStringLiteral("%1: a clean frame got low confidence (%2).")
                               .arg(QLatin1String(name))
                               .arg(lowest));
}

void testSyntheticMotion() {
    Scene pan;
    pan.motion = [](std::int64_t f) {
        return MotionMatrix::translation(0.0131 * f, -0.0073 * f); // 2.4 / -1.3 px per frame
    };
    expectTrack("pan (sub-pixel)", pan, 24, MotionModel::Translation, 0.6);
    expectTrack("pan with TRS model", pan, 24, MotionModel::TRS, 0.8);

    Scene fast;
    fast.motion = [](std::int64_t f) { return MotionMatrix::translation(0.05 * f, 0.02 * f); };
    expectTrack("fast pan (9 px/frame)", fast, 16, MotionModel::Translation, 0.8);

    Scene zoom;
    zoom.motion = [](std::int64_t f) {
        return params(0.002 * f, 0.001 * f, 0.4 * f, std::pow(1.008, f), std::pow(1.008, f));
    };
    expectTrack("zoom + rotation", zoom, 24, MotionModel::TRS, 1.0);

    Scene affine;
    affine.motion = [](std::int64_t f) {
        return params(0.003 * f, 0.0, 0.2 * f, std::pow(1.006, f), std::pow(0.996, f), 0.004 * f);
    };
    expectTrack("affine (shear)", affine, 20, MotionModel::Affine, 1.2);

    Scene perspective;
    perspective.motion = [](std::int64_t f) {
        return params(0.002 * f, 0.0, 0.1 * f, 1.0, 1.0, 0.0, 0.012 * f, 0.004 * f);
    };
    expectTrack("perspective", perspective, 20, MotionModel::Perspective, 1.5);

    // A foreground object that moves on its own (12% of the picture) must
    // not pull the background motion.
    Scene foreground = pan;
    foreground.foreground = true;
    expectTrack("moving foreground", foreground, 20, MotionModel::TRS, 1.0);
    std::printf("synthetic motion: pans, zoom, rotation, affine, perspective, foreground ok\n");
}

void testStaticImage() {
    Scene still;
    SyntheticSource source(still);
    TrackJob job = makeJob(20, MotionModel::TRS);
    const TrackRunResult result = run(job, source);
    require(trackError(result.track, still, 20) < 0.05,
            "A static picture must give no motion.");
    for (const TrackSample& sample : result.track.samples) {
        require(sample.confidence > 0.8F && !sample.has(TrackFlags::LowConfidence) &&
                    !sample.has(TrackFlags::SceneCut),
                "A static picture must be tracked with full confidence.");
    }
    require(TrackKeyWriter::markers(result.track).empty(), "A static picture needs no markers.");
    EffectInstance tracker = EffectStack::instanceOf(TrackerResults::TrackerId);
    TrackKeySettings keys;
    const int written = TrackKeyWriter::writeKeys(&tracker, TrackKeyWriter::curves(result.track, keys),
                                                  keys);
    require(written == 0 && tracker.animation.isEmpty(),
            "A static picture must not write keyframes (static values instead).");

    // Featureless: few vectors -> low confidence, motion held, marker.
    Scene flat;
    flat.gain = 0.0F;
    SyntheticSource flatSource(flat);
    const TrackRunResult blank = run(job, flatSource);
    bool allLow = true;
    for (std::size_t i = 1; i < blank.track.samples.size(); ++i) {
        allLow = allLow && blank.track.samples[i].has(TrackFlags::LowConfidence);
    }
    require(allLow && blank.track.absoluteAt(10).isIdentity(1e-9) &&
                !TrackKeyWriter::markers(blank.track).empty(),
            "A featureless (black) picture must be low confidence, hold and get a marker.");
    std::printf("static / featureless pictures ok\n");
}

void testSceneCut() {
    Scene scene;
    scene.cutAt = 12;
    scene.motion = [](std::int64_t f) {
        // A pan before the cut; after it the new shot pans the other way.
        return f < 12 ? MotionMatrix::translation(0.012 * f, 0.0)
                      : MotionMatrix::translation(-0.01 * (f - 12), 0.004 * (f - 12));
    };
    SyntheticSource source(scene);
    const TrackRunResult result = run(makeJob(24, MotionModel::TRS), source);
    const TrackSample* cut = result.track.at(12);
    require(cut && cut->has(TrackFlags::SceneCut) && cut->has(TrackFlags::Interpolated) &&
                cut->confidence == 0.0F,
            "The scene cut must be detected.");
    int cuts = 0;
    for (const TrackSample& sample : result.track.samples) {
        cuts += sample.has(TrackFlags::SceneCut) ? 1 : 0;
    }
    require(cuts == 1, QStringLiteral("Exactly one cut expected, found %1.").arg(cuts));
    require(cornerError(result.track.absoluteAt(12), result.track.absoluteAt(11)) < 1e-6,
            "The motion must hold across the cut.");
    // After the cut the new shot's motion continues from the held state.
    const MotionMatrix after = *result.track.absoluteAt(12).inverse() * result.track.absoluteAt(23);
    require(cornerError(after, scene.motion(23)) < 0.8,
            "The new shot must be tracked after the cut.");
    const std::vector<TrackMarker> markers = TrackKeyWriter::markers(result.track);
    bool cutMarker = false;
    for (const TrackMarker& marker : markers) {
        cutMarker = cutMarker || (marker.kind == TrackMarker::Kind::SceneCut && marker.frame == 12);
    }
    require(cutMarker, "A scene cut marker must be set at the cut.");
    std::printf("scene cut: detected, held, marker ok\n");
}

void testDarkFrames() {
    Scene scene;
    scene.darkFirst = 8;
    scene.darkLast = 10;
    scene.motion = [](std::int64_t f) { return MotionMatrix::translation(0.01 * f, 0.005 * f); };
    SyntheticSource source(scene);
    const TrackRunResult result = run(makeJob(20, MotionModel::TRS), source);
    for (std::int64_t f = 8; f <= 10; ++f) {
        const TrackSample* sample = result.track.at(f);
        require(sample && sample->has(TrackFlags::LowConfidence) &&
                    sample->has(TrackFlags::Interpolated),
                QStringLiteral("Dark frame %1 must be low confidence and interpolated.").arg(f));
    }
    require(!result.track.at(9)->has(TrackFlags::SceneCut),
            "A dark stretch is not a scene cut.");
    const double error = trackError(result.track, scene, 20);
    require(error < 1.5, QStringLiteral("Interpolation over the dark frames is off by %1 px.").arg(error));
    bool marker = false;
    for (const TrackMarker& m : TrackKeyWriter::markers(result.track)) {
        marker = marker || (m.kind == TrackMarker::Kind::LowConfidence && m.frame <= 8 &&
                            m.frame + m.frames > 10);
    }
    require(marker, "The dark frames must get a low-confidence marker.");
    std::printf("dark frames: low confidence, interpolated (%.2f px), marker ok\n", error);
}

void testFrameRates() {
    // A 25 fps source on a 50 fps timeline: every source frame twice.
    Scene scene;
    scene.motion = [](std::int64_t f) { return MotionMatrix::translation(0.015 * f, 0.0); };
    SyntheticSource source(scene);
    source.map = [](std::int64_t frame) { return frame / 2; };
    const TrackRunResult result = run(makeJob(30, MotionModel::TRS), source);
    int duplicates = 0;
    for (const TrackSample& sample : result.track.samples) {
        duplicates += sample.has(TrackFlags::Duplicate) ? 1 : 0;
    }
    require(duplicates == 15, QStringLiteral("15 repeated frames expected, %1 found.").arg(duplicates));
    require(trackError(result.track, scene, 30, source.map) < 0.6,
            "Repeated frames must not add motion.");
    // A 25 fps source on a 24000/1001 timeline: exact mapping, some source
    // frames are skipped (a double step).
    const FrameRate timeline(24000, 1001);
    const FrameRate sourceRate(25, 1);
    SyntheticSource ntsc(scene);
    ntsc.map = [&](std::int64_t frame) {
        return mapToSourceFrame(timeline.timeOfFrame(frame), sourceRate, FrameRateConversion::Nearest)
            .frame;
    };
    TrackJob job = makeJob(48, MotionModel::TRS);
    job.rate = timeline;
    const TrackRunResult rated = run(job, ntsc);
    require(trackError(rated.track, scene, 48, ntsc.map) < 0.8,
            "The motion must follow the exact rate mapping.");
    std::printf("frame rates: repeated and skipped source frames ok\n");
}

// --- Stage 3: cache, cancel, resume ----------------------------------------

void testCache() {
    Scene scene;
    scene.motion = [](std::int64_t f) { return params(0.01 * f, 0.004 * f, 0.2 * f); };
    SyntheticSource source(scene);
    const std::int64_t frames = 30;
    TrackJob job = makeJob(frames, MotionModel::TRS);
    const TrackRunResult first = run(job, source);
    require(first.computed == frames && first.reused == 0, "A first run must measure every frame.");

    job.previous = first.track;
    source.reads = 0;
    const TrackRunResult second = run(job, source);
    require(second.computed == 0 && second.reused == frames && source.reads == 0,
            "An unchanged job must come from the cache without decoding.");
    require(trackError(second.track, scene, frames) == trackError(first.track, scene, frames),
            "The cached result must be the same.");

    // Key settings are not analysis settings: same keys.
    TrackJob keysOnly = job;
    keysOnly.settings = job.settings;
    require(trackSampleKey(keysOnly, source, 5) == trackSampleKey(job, source, 5),
            "Equal jobs must give equal keys.");

    // A region animated from frame 10: frames 10.. are measured again (the
    // pair 9 -> 10 sees the new region in its later frame).
    TrackJob region = job;
    region.region = [](std::int64_t frame) {
        TrackRegion r;
        if (frame >= 10) {
            r.width = 0.6F;
        }
        return r;
    };
    const TrackRunResult regionRun = run(region, source);
    require(regionRun.computed == frames - 10 && regionRun.reused == 10,
            QStringLiteral("A region change from frame 10 must measure 20 frames, measured %1.")
                .arg(regionRun.computed));

    // A mask whose content changes from frame 20.
    TrackJob masked = job;
    masked.mask = [](std::int64_t, int w, int h) {
        return std::vector<float>(static_cast<std::size_t>(w) * static_cast<std::size_t>(h), 1.0F);
    };
    masked.maskKey = [](std::int64_t frame) { return frame >= 20 ? 2ULL : 1ULL; };
    const TrackRunResult maskBase = run(masked, source);
    masked.previous = maskBase.track;
    masked.maskKey = [](std::int64_t frame) { return frame >= 20 ? 3ULL : 1ULL; };
    const TrackRunResult maskRun = run(masked, source);
    require(maskRun.computed == frames - 20, "A mask change must measure only its frames.");

    // Model / analysis settings / source identity invalidate everything.
    TrackJob model = job;
    model.settings.model = MotionModel::Affine;
    require(run(model, source).computed == frames, "A model change must measure everything.");
    SyntheticSource other(scene, 0x9999);
    require(run(job, other).computed == frames, "Another source must measure everything.");
    TrackJob otherRate = job;
    otherRate.rate = FrameRate(25, 1);
    require(run(otherRate, source).computed == frames, "Another rate must measure everything.");

    // Cancel after 12 frames, resume: only the rest is measured, the result
    // equals the uninterrupted run.
    TrackJob fresh = makeJob(frames, MotionModel::TRS);
    std::atomic<bool> cancel{false};
    const TrackRunResult partial = runTrackAnalysis(
        fresh, source, &cancel,
        [&](const TrackProgress& progress) {
            if (progress.done == 12) {
                cancel = true;
            }
        });
    require(partial.cancelled && partial.track.samples.size() == 12,
            "A cancelled run must stop and keep what it measured.");
    fresh.previous = partial.track;
    std::vector<int> progressDone;
    const TrackRunResult resumed = runTrackAnalysis(
        fresh, source, nullptr,
        [&](const TrackProgress& progress) { progressDone.push_back(progress.done); });
    require(!resumed.cancelled && resumed.reused == 12 && resumed.computed == frames - 12,
            "Resume must continue where the cancel stopped.");
    require(static_cast<int>(progressDone.size()) == frames && progressDone.back() == frames,
            "Progress must be reported per frame up to the total.");
    for (std::size_t i = 0; i < resumed.track.samples.size(); ++i) {
        require(resumed.track.samples[i].delta.distance(first.track.samples[i].delta) < 1e-12,
                "A resumed run must equal an uninterrupted one.");
    }
    std::printf("cache: reuse, region / mask / settings invalidation, cancel + resume ok\n");
}

// --- keys -------------------------------------------------------------------

void testKeyReduction() {
    std::vector<std::int64_t> frames;
    std::vector<double> line;
    std::vector<double> corner;
    std::vector<double> noisy;
    std::mt19937 random(3);
    std::uniform_real_distribution<double> jitter(-0.0001, 0.0001);
    for (int f = 0; f < 100; ++f) {
        frames.push_back(f);
        line.push_back(0.01 * f);
        corner.push_back(f < 40 ? 0.01 * f : 0.4 - 0.02 * (f - 40));
        noisy.push_back(0.005 * f + jitter(random));
    }
    require(TrackKeyWriter::reduce(frames, line, 0.0005).size() == 2, "A line needs two keys.");
    const std::vector<std::size_t> cornerKeys = TrackKeyWriter::reduce(frames, corner, 0.0005);
    require(cornerKeys.size() == 3 && cornerKeys[1] == 40, "A corner needs a key at the corner.");
    require(TrackKeyWriter::reduce(frames, noisy, 0.0005).size() == 2,
            "Noise below the tolerance must not add keys.");

    // A real track: keys reproduce the curve within the tolerance; with
    // smoothing the jitter is gone.
    Scene scene;
    scene.motion = [](std::int64_t f) {
        return MotionMatrix::translation(0.01 * f + 0.003 * std::sin(f * 1.7), 0.0);
    };
    SyntheticSource source(scene);
    const TrackRunResult result = run(makeJob(40, MotionModel::Translation), source);
    EffectInstance tracker = EffectStack::instanceOf(TrackerResults::TrackerId);
    TrackKeySettings keys;
    keys.model = MotionModel::Translation;
    keys.tolerance = 0.0002F;
    const TrackCurves curves = TrackKeyWriter::curves(result.track, keys);
    const int written = TrackKeyWriter::writeKeys(&tracker, curves, keys);
    const EffectDefinition* definition = EffectCatalog::instance().find(TrackerResults::TrackerId);
    double worst = 0.0;
    for (std::size_t i = 0; i < curves.size(); ++i) {
        const MotionParameters keyed =
            TrackerSettings::motion(definition->normalizedValues(tracker.valuesAt(curves.frames[i])));
        worst = std::max(worst, std::abs(keyed.tx - curves.channels[0][i]));
    }
    require(written > 2 && written < 80 && worst <= 0.0002 + 1e-6,
            QStringLiteral("Keys must follow the curve within the tolerance (%1 keys, %2 off).")
                .arg(written)
                .arg(worst));
    TrackKeySettings smooth = keys;
    smooth.smoothing = 4;
    EffectInstance smoothed = EffectStack::instanceOf(TrackerResults::TrackerId);
    const int smoothKeys =
        TrackKeyWriter::writeKeys(&smoothed, TrackKeyWriter::curves(result.track, smooth), smooth);
    require(smoothKeys < written, "Smoothing must reduce the keys of a jittery track.");

    // Jitter only (stabilise keeping the camera path): small output.
    TrackKeySettings jitterKeys = keys;
    jitterKeys.jitterOnly = true;
    jitterKeys.stabilizeSmoothing = 8;
    const TrackCurves jitterCurves = TrackKeyWriter::curves(result.track, jitterKeys);
    double largest = 0.0;
    for (const double tx : jitterCurves.channels[0]) {
        largest = std::max(largest, std::abs(tx));
    }
    require(largest < 0.02, "Jitter-only output must remove the camera path.");
    std::printf("keys: reduction, tolerance, smoothing, jitter only (%d / %d keys) ok\n", written,
                smoothKeys);
}

// --- Stage 4: node graph ----------------------------------------------------

void testTransformKernel() {
    const QImage input = ramp(32, 16);
    // 2 px right = 2/16 picture heights.
    auto shifted = [&](int edge, float tx) {
        EffectStack stack;
        const int node = addNode(stack, QStringLiteral("transform.transform"));
        setValue(stack, node, TransformValues::Edge, static_cast<float>(edge));
        setValue(stack, node, TransformValues::TranslateX, tx);
        stack.connect(EffectStack::MediaIn, node);
        stack.connect(node, EffectStack::MediaOut);
        return stack.chain({}).applyReference(input);
    };
    const QImage transparent = shifted(0, 0.125F);
    require(near(pixel(transparent, 0, 5)[3], 0.0F) && near(pixel(transparent, 1, 5)[3], 0.0F) &&
                near(pixel(transparent, 10, 5)[0], pixel(input, 8, 5)[0]) &&
                near(pixel(transparent, 10, 5)[1], pixel(input, 8, 5)[1]) &&
                near(pixel(transparent, 10, 5)[3], 1.0F),
            "An integer shift must move the pixels exactly; the uncovered edge is transparent.");
    const QImage clamp = shifted(1, 0.125F);
    require(near(pixel(clamp, 0, 5)[0], pixel(input, 0, 5)[0]) && near(pixel(clamp, 0, 5)[3], 1.0F),
            "Clamp must repeat the edge pixel.");
    const QImage mirror = shifted(2, 0.125F);
    require(near(pixel(mirror, 0, 5)[3], 1.0F) &&
                (near(pixel(mirror, 0, 5)[0], pixel(input, 1, 5)[0]) ||
                 near(pixel(mirror, 0, 5)[0], pixel(input, 2, 5)[0])),
            "Mirror must reflect the picture at its edge.");
    const QImage crop = [&] {
        EffectStack stack;
        const int node = addNode(stack, QStringLiteral("transform.transform"));
        setValue(stack, node, TransformValues::Edge, 3.0F);
        setValue(stack, node, TransformValues::CropZoom, 1.25F);
        setValue(stack, node, TransformValues::TranslateX, 0.05F);
        stack.connect(EffectStack::MediaIn, node);
        stack.connect(node, EffectStack::MediaOut);
        return stack.chain({}).applyReference(input);
    }();
    require(near(pixel(crop, 0, 0)[3], 1.0F) && near(pixel(crop, 31, 15)[3], 1.0F),
            "Crop must zoom so no edge is visible.");

    // Bilinear vs bicubic at a half pixel: both between the neighbours.
    EffectStack half;
    const int node = addNode(half, QStringLiteral("transform.transform"));
    setValue(half, node, TransformValues::TranslateX, 0.5F / 16.0F);
    setValue(half, node, TransformValues::Filter, 0.0F);
    half.connect(EffectStack::MediaIn, node);
    half.connect(node, EffectStack::MediaOut);
    const QImage bilinear = half.chain({}).applyReference(input);
    require(near(pixel(bilinear, 10, 3)[0],
                 0.5F * (pixel(input, 9, 3)[0] + pixel(input, 10, 3)[0])),
            "Bilinear must interpolate between the neighbours.");

    // Concatenation: Match-Move then Stabilize with the same tracker cancel
    // into no pass; two shifts merge into one pass.
    EffectStack graph;
    const int tracker = addNode(graph, TrackerResults::TrackerId);
    setValue(graph, tracker, TrackerValues::FirstMotion + 0, 0.1F);
    setValue(graph, tracker, TrackerValues::FirstMotion + 2, 5.0F);
    const int a = addNode(graph, QStringLiteral("transform.transform"));
    const int b = addNode(graph, QStringLiteral("transform.transform"),
                          {1.0F}); // Stabilize
    require(graph.connect(EffectStack::MediaIn, a) && graph.connect(a, b) &&
                graph.connect(b, EffectStack::MediaOut) &&
                graph.connect(tracker, a, EffectPorts::Motion) &&
                graph.connect(tracker, b, EffectPorts::Motion),
            "Tracker -> Transform wiring failed.");
    require(graph.isConnected() && countTransformPasses(graph.chain({})) == 0,
            "Match-move followed by its stabilize must concatenate to nothing.");
    setValue(graph, b, TransformValues::Mode, 0.0F);
    require(countTransformPasses(graph.chain({})) == 1,
            "Two consecutive transforms must concatenate into one pass.");
    // Invert: Stabilize applies the inverse of the tracked motion.
    EffectStack inverse;
    const int t2 = addNode(inverse, TrackerResults::TrackerId);
    setValue(inverse, t2, TrackerValues::FirstMotion + 0, 0.125F);
    const int stab = addNode(inverse, QStringLiteral("transform.transform"), {1.0F});
    inverse.connect(EffectStack::MediaIn, stab);
    inverse.connect(stab, EffectStack::MediaOut);
    inverse.connect(t2, stab, EffectPorts::Motion);
    const QImage stabilized = inverse.chain({}).applyReference(input);
    require(near(pixel(stabilized, 8, 5)[0], pixel(input, 10, 5)[0]) &&
                near(pixel(stabilized, 31, 5)[3], 0.0F),
            "Stabilize must move the picture back by the tracked motion.");
    std::printf("transform kernel: shift, edges, crop, filters, concatenation, invert ok\n");
}

void testGraphPorts() {
    EffectStack stack;
    const int tracker = addNode(stack, TrackerResults::TrackerId);
    const int transform = addNode(stack, QStringLiteral("transform.transform"));
    const int blur = addNode(stack, QStringLiteral("blur.gaussian"));
    const int rect = addNode(stack, QStringLiteral("mask.rectangle"));
    require(stack.streamOf(tracker) == EffectStream::Transform, "A tracker puts out motion.");
    require(!stack.connect(tracker, transform, EffectPorts::Main) &&
                !stack.connect(tracker, transform, EffectPorts::Mask) &&
                !stack.connect(tracker, blur, EffectPorts::Main) &&
                !stack.connect(tracker, EffectStack::MediaOut),
            "Motion must not go into image or mask ports.");
    require(!stack.connect(EffectStack::MediaIn, transform, EffectPorts::Motion) &&
                !stack.connect(rect, transform, EffectPorts::Motion),
            "Images and masks must not go into the motion port.");
    require(stack.connect(rect, tracker, EffectPorts::Mask) &&
                stack.connect(tracker, transform, EffectPorts::Motion),
            "Analysis mask and motion wiring must be accepted.");
    require(stack.bestPort(tracker, transform) == EffectPorts::Motion ||
                stack.bestPort(tracker, transform) < 0,
            "Auto-connection must not put motion into an image port.");

    // Project round trip with an analysed track.
    MotionTrack track;
    track.rate = FrameRate(24, 1);
    TrackSample sample;
    sample.frame = 3;
    sample.flags = TrackFlags::Measured | TrackFlags::First;
    sample.confidence = 1.0F;
    sample.key = 77;
    track.samples.push_back(sample);
    const int index = stack.indexOfNode(tracker);
    EffectInstance node = stack.instances()[static_cast<std::size_t>(index)];
    node.animation.setKey(TrackerValues::FirstMotion, 3, 0.2F);
    stack.setNodeData(index, node.values, node.animation, std::make_shared<const MotionTrack>(track));
    const EffectStack loaded = EffectStack::fromJson(
        QJsonDocument::fromJson(QJsonDocument(stack.toJson()).toJson()).array());
    require(loaded == stack && loaded.sourceOf(transform, EffectPorts::Motion) == tracker &&
                loaded.instances()[static_cast<std::size_t>(loaded.indexOfNode(tracker))].track &&
                loaded.instances()[static_cast<std::size_t>(loaded.indexOfNode(tracker))]
                        .track->samples.front()
                        .key == 77,
            "Motion wires and the analysis cache must survive the project file.");
    const EffectStack rescaled = stack.rescaled(FrameRate(24, 1), FrameRate(48, 1));
    require(rescaled.instances()[static_cast<std::size_t>(index)].track->samples.front().frame == 6,
            "A rate change must move the cached track.");

    // Removing the tracker unplugs its consumers.
    require(stack.remove(stack.indexOfNode(tracker)) &&
                stack.sourceOf(transform, EffectPorts::Motion) == EffectStack::Unconnected,
            "Removing a tracker must disconnect its motion.");
    std::printf("graph: port types, JSON, rescale, removal ok\n");
}

void testMergeMotion() {
    // Media In as background; its green version moved 2 px right as
    // foreground over it (Merge with a motion input, transparent edge).
    EffectStack stack;
    const int green = addNode(stack, QStringLiteral("overlay.color"), {0.0F, 1.0F, 0.0F, 1.0F, 0.0F});
    const int merge = addNode(stack, QStringLiteral("composite.merge"));
    const int tracker = addNode(stack, TrackerResults::TrackerId);
    setValue(stack, tracker, TrackerValues::FirstMotion, 0.125F);
    require(stack.connect(EffectStack::MediaIn, green) &&
                stack.connect(EffectStack::MediaIn, merge, EffectPorts::Main) &&
                stack.connect(green, merge, EffectPorts::Second) &&
                stack.connect(merge, EffectStack::MediaOut),
            "Merge wiring failed.");
    QImage red(16, 16, QImage::Format_RGBA32FPx4);
    red.fill(QColor::fromRgbF(1.0F, 0.0F, 0.0F, 1.0F));
    const QImage plain = stack.chain({}).applyReference(red);
    require(near(pixel(plain, 0, 4)[1], 1.0F), "Without motion the foreground covers everything.");
    require(stack.connect(tracker, merge, EffectPorts::Motion), "Merge motion wiring failed.");
    const QImage moved = stack.chain({}).applyReference(red);
    require(near(pixel(moved, 0, 4)[0], 1.0F) && near(pixel(moved, 0, 4)[1], 0.0F) &&
                near(pixel(moved, 5, 4)[1], 1.0F),
            "The merge must move the foreground by the tracked motion (match-move).");
    std::printf("merge: match-moved foreground ok\n");
}

// --- results into the graph, markers, overlay --------------------------------

void testResultsAndMarkers() {
    Scene scene;
    scene.cutAt = 15;
    scene.motion = [](std::int64_t f) {
        return f < 15 ? MotionMatrix::translation(0.01 * f, 0.004 * f)
                      : MotionMatrix::translation(-0.008 * (f - 15), 0.0);
    };
    SyntheticSource source(scene);

    EffectStack stack;
    const int tracker = addNode(stack, TrackerResults::TrackerId);
    const int transform = addNode(stack, QStringLiteral("transform.transform"),
                                  {1.0F, 3.0F}); // Stabilize, Crop
    stack.connect(EffectStack::MediaIn, transform);
    stack.connect(transform, EffectStack::MediaOut);
    stack.connect(tracker, transform, EffectPorts::Motion);
    setValue(stack, tracker, TrackerValues::AnalysisSize, 3.0F); // full size

    TimelineClip clip;
    clip.id = 1;
    clip.sourcePath = "synthetic.mov";
    clip.startFrame = 100;
    clip.durationFrames = 30;
    clip.sourceStartFrame = 0;
    TrackJob job;
    require(TrackerResults::buildJob(stack, tracker, clip, FrameRate(24, 1), {}, &job) &&
                job.firstFrame == 0 && job.lastFrame == 29 && job.settings.analysisHeight == 0,
            "The job must cover the clip's source frames.");
    const TrackRunResult result = run(job, source);
    const TrackerResults::Applied applied = TrackerResults::apply(&stack, tracker, result.track);
    require(applied.ok && applied.keys > 0 && applied.sceneCuts == 1,
            "The analysis must be written as keys.");
    const EffectInstance& node = stack.instances()[static_cast<std::size_t>(stack.indexOfNode(tracker))];
    require(node.track && node.track->samples.size() == 30, "The track must be cached on the node.");
    const EffectDefinition* definition = EffectCatalog::instance().find(TrackerResults::TrackerId);
    const MotionParameters at10 =
        TrackerSettings::motion(definition->normalizedValues(node.valuesAt(10)));
    require(std::abs(at10.tx - 0.1) < 0.006 && std::abs(at10.ty - 0.04) < 0.006,
            "The keyed result must be the tracked motion.");
    const EffectInstance& consumer =
        stack.instances()[static_cast<std::size_t>(stack.indexOfNode(transform))];
    require(consumer.values[TransformValues::CropZoom] > 1.05F,
            "A stabilising Crop consumer must get the zoom that hides the edges.");
    bool cutMarker = false;
    for (const ClipMarker& marker : applied.markers) {
        cutMarker = cutMarker || (marker.kind == ClipMarkerKind::SceneCut && marker.sourceFrame == 15 &&
                                  marker.ownerNode == tracker);
    }
    require(cutMarker, "The cut must become a clip marker of the tracker.");
    // The rendered chain at frame 10 stabilises: one Transform pass.
    EffectContext context;
    context.frame = 10;
    context.sourceFrame = 10;
    context.totalFrames = 30;
    require(countTransformPasses(stack.chain(context)) == 1, "The stabiliser must render.");

    // Cancelled: only the cache is stored, no keys.
    EffectStack cancelled = stack;
    TrackerResults::clear(&cancelled, tracker);
    const TrackerResults::Applied cacheOnly =
        TrackerResults::apply(&cancelled, tracker, result.track, true);
    const EffectInstance& cleared =
        cancelled.instances()[static_cast<std::size_t>(cancelled.indexOfNode(tracker))];
    require(cacheOnly.ok && cacheOnly.keys == 0 && cleared.track &&
                !cleared.animation.isAnimated(TrackerValues::FirstMotion),
            "A cancelled run must only store the cache.");

    // Markers on the clip: replaced per owner, shown in range, rescaled
    // with the timeline rate, saved and loaded.
    std::vector<ClipMarker> existing{{3, 1, ClipMarkerKind::Note, "note", 0},
                                     {7, 2, ClipMarkerKind::Tracking, "old", tracker}};
    const std::vector<ClipMarker> merged =
        TrackerResults::replaceMarkers(existing, tracker, applied.markers);
    require(merged.front().label == "note" &&
                std::none_of(merged.begin(), merged.end(),
                             [](const ClipMarker& m) { return m.label == "old"; }),
            "New markers must replace only the tracker's own.");
    TimelineModel model;
    model.setFrameRate(FrameRate(24, 1));
    const int clipId = model.addClip("synthetic.mov", fxtest::FirstVideoTrack, 100, 30);
    require(model.setClipMarkers(clipId, merged), "setClipMarkers failed.");
    model.setClipSourceStartFrame(clipId, 10);
    const std::vector<std::pair<int, int>> visible =
        TimelineModel::visibleMarkerRanges(*model.clipById(clipId));
    require(!visible.empty() && visible.front().first == 100 + (15 - 10),
            "Markers must sit on their source frame (the note before the in-point is hidden).");
    model.setFrameRate(FrameRate(48, 1));
    require(model.clipById(clipId)->markers.back().sourceFrame == 30,
            "Markers must follow a timeline rate change.");
    const std::vector<ClipMarker> loaded = clipMarkersFromJson(clipMarkersToJson(merged));
    require(loaded == merged, "Markers must survive the project file.");

    // Viewer overlay: the tracked frame follows the motion.
    TrackerOverlay overlay(definition->normalizedValues({}));
    overlay.setTrackedFrame(MotionMatrix::translation(0.1, 0.0), 1.0F);
    const std::vector<QPointF> corners = overlay.trackedCorners(QSize(320, 180));
    require(corners.size() == 4 && std::abs(corners[0].x() - 18.0) < 1e-6 &&
                std::abs(corners[0].y()) < 1e-6,
            "The tracked frame must be the region moved by the motion.");
    std::printf("results: keys, cache, auto-crop, markers, overlay ok\n");
}

// --- end to end through FFmpeg ----------------------------------------------

bool writeClip(const QString& path, const Scene& scene, int frames, const FrameRate& rate,
               ExportCodec codec = ExportCodec::FFV1) {
    ExportFormat format;
    format.codec = codec;
    format.container = codec == ExportCodec::FFV1 ? QStringLiteral("mkv") : QStringLiteral("mov");
    format.resolution = QSize(Width, Height);
    format.bitDepth = 8;
    format = format.normalized();
    FFmpegVideoEncoder encoder;
    QString error;
    if (!encoder.open(path, format, rate, false, &error)) {
        std::fprintf(stderr, "encoder: %s\n", qPrintable(error));
        return false;
    }
    for (int f = 0; f < frames; ++f) {
        const LumaImage luma = scene.render(f);
        QImage image(Width, Height, QImage::Format_RGBA8888);
        for (int y = 0; y < Height; ++y) {
            uchar* row = image.scanLine(y);
            for (int x = 0; x < Width; ++x) {
                const int v = std::clamp(static_cast<int>(std::lround(luma.at(x, y) * 255.0F)), 0, 255);
                row[x * 4] = row[x * 4 + 1] = row[x * 4 + 2] = static_cast<uchar>(v);
                row[x * 4 + 3] = 255;
            }
        }
        if (!encoder.encodeVideoFrame(image, f, &error)) {
            std::fprintf(stderr, "encode: %s\n", qPrintable(error));
            return false;
        }
    }
    return encoder.finish(&error);
}

void testFileAnalysis() {
    QTemporaryDir dir;
    require(dir.isValid(), "No temporary directory.");
    const QString path = dir.filePath(QStringLiteral("pan.mkv"));
    Scene scene;
    scene.motion = [](std::int64_t f) { return params(0.012 * f, -0.006 * f, 0.15 * f); };
    const int frames = 40;
    require(writeClip(path, scene, frames, FrameRate(25, 1)), "Could not write the test clip.");

    auto analyse = [&](const FrameRate& timeline, std::int64_t count, LumaFrameReader* reader) {
        LumaFrameReader::Options options;
        options.path = path;
        options.timelineRate = timeline;
        options.sourceRate = FrameRate(25, 1);
        options.sourceFrameCount = frames;
        options.conversion = FrameRateConversion::Nearest;
        options.analysisHeight = 0;
        QString error;
        require(reader->open(options, &error), QStringLiteral("Reader: %1").arg(error));
        TrackJob job = makeJob(count, MotionModel::TRS);
        job.rate = timeline;
        return run(job, *reader);
    };
    LumaFrameReader same;
    const TrackRunResult direct = analyse(FrameRate(25, 1), frames, &same);
    const double error = trackError(direct.track, scene, frames);
    require(error < 1.0, QStringLiteral("File analysis is off by %1 px.").arg(error));
    std::printf("  reader: %d seeks, %d decoded frames for %d frames\n", same.seeks(), same.decodedFrames(), frames);
    require(same.seeks() <= 1, "Sequential analysis must not seek per frame.");

    // A 24000/1001 timeline over the 25 fps file.
    LumaFrameReader ntsc;
    const FrameRate timeline(24000, 1001);
    const std::int64_t count = 36;
    const TrackRunResult mapped = analyse(timeline, count, &ntsc);
    const auto map = [&](std::int64_t frame) { return ntsc.sourceFrameOf(frame); };
    require(map(count - 1) > count - 1, "The 25 fps source must run ahead of the NTSC timeline.");
    const double mappedError = trackError(mapped.track, scene, count, map);
    require(mappedError < 1.2,
            QStringLiteral("Analysis across frame rates is off by %1 px.").arg(mappedError));
    // A 50 fps timeline: repeated frames.
    LumaFrameReader doubled;
    const TrackRunResult fifty = analyse(FrameRate(50, 1), 60, &doubled);
    int duplicates = 0;
    for (const TrackSample& sample : fifty.track.samples) {
        duplicates += sample.has(TrackFlags::Duplicate) ? 1 : 0;
    }
    int repeated = 0;
    for (std::int64_t f = 1; f < 60; ++f) {
        repeated += doubled.sourceFrameOf(f) == doubled.sourceFrameOf(f - 1) ? 1 : 0;
    }
    require(repeated >= 29 && duplicates == repeated,
            QStringLiteral("A 50 fps timeline must repeat every 25 fps frame (%1 of %2).")
                .arg(duplicates)
                .arg(repeated));
    // Cache: the same file again is reused, a touched file is not.
    LumaFrameReader again;
    LumaFrameReader::Options options;
    options.path = path;
    options.timelineRate = FrameRate(25, 1);
    options.sourceRate = FrameRate(25, 1);
    options.sourceFrameCount = frames;
    options.analysisHeight = 0;
    require(again.open(options), "Reader reopen failed.");
    TrackJob job = makeJob(frames, MotionModel::TRS);
    job.rate = FrameRate(25, 1);
    job.previous = direct.track;
    const TrackRunResult cached = run(job, again);
    require(cached.reused == frames && again.decodedFrames() == 0,
            "Reopening the same file must use the cache without decoding.");
    std::printf("file analysis (FFV1): %.2f px; 23.976 timeline %.2f px; 50 fps duplicates; cache ok\n",
                error, mappedError);
}

// ProRes 422 HQ (10 bit 4:2:2, QuickTime) as dropped from the file manager:
// the reader must give the same picture as for any other file.
void testProResShot() {
    QTemporaryDir dir;
    require(dir.isValid(), "No temporary directory.");
    const QString path = dir.filePath(QStringLiteral("pan_hq.mov"));
    Scene scene;
    scene.motion = [](std::int64_t f) { return params(0.012 * f, -0.006 * f, 0.15 * f); };
    const int frames = 30;
    require(writeClip(path, scene, frames, FrameRate(25, 1), ExportCodec::ProRes422HQ),
            "Could not write the ProRes test clip.");
    LumaFrameReader reader;
    LumaFrameReader::Options options;
    options.path = path;
    options.timelineRate = FrameRate(25, 1);
    options.sourceRate = FrameRate(25, 1);
    options.sourceFrameCount = frames;
    options.analysisHeight = 0;
    QString error;
    require(reader.open(options, &error), QStringLiteral("ProRes reader: %1").arg(error));
    const std::optional<LumaImage> read = reader.luma(0);
    require(read.has_value(), "ProRes frame 0 could not be read.");
    const LumaImage& first = *read;
    double diff = 0.0;
    const LumaImage expected = scene.render(0);
    for (int y = 0; y < first.height; ++y) {
        for (int x = 0; x < first.width; ++x) {
            diff = std::max(diff, static_cast<double>(std::abs(first.at(x, y) - expected.at(x, y))));
        }
    }
    std::printf("  prores: %dx%d, max diff %.3f\n", first.width, first.height, diff);
    require(first.width == Width && first.height == Height && diff < 0.08, "ProRes frames must read like the scene.");
    TrackJob job = makeJob(frames, MotionModel::TRS);
    job.rate = FrameRate(25, 1);
    const TrackRunResult result = run(job, reader);
    const double offBy = trackError(result.track, scene, frames);
    require(offBy < 1.0, QStringLiteral("ProRes analysis is off by %1 px.").arg(offBy));
    // The reported case: the shot is a Media node (Time Offset 5) wired into
    // the tracker's Source inside a Composition clip. The analysis must read
    // that file (footageReader), not the clip's empty Media In.
    EffectStack graph;
    EffectInstance mediaNode = EffectStack::instanceOf(QStringLiteral("composite.media"));
    mediaNode.media = path;
    mediaNode.values[1] = 5.0F; // Time Offset
    const int mediaIndex = graph.addUnconnected(std::move(mediaNode));
    const int mediaId = graph.instances()[static_cast<std::size_t>(mediaIndex)].nodeId;
    const int trackerIndex = graph.addUnconnected(EffectStack::instanceOf(TrackerResults::TrackerId));
    const int trackerId = graph.instances()[static_cast<std::size_t>(trackerIndex)].nodeId;
    require(graph.connect(mediaId, trackerId, EffectPorts::Main), "Media node -> tracker Source");
    TimelineClip composition;
    composition.id = 7;
    composition.sourcePath = CompositionSourcePath;
    composition.durationFrames = frames - 5;
    LumaFrameReader::Options fromGraph;
    QString reason;
    require(!TrackerResults::footageReader(graph, trackerId, composition, FrameRate(25, 1),
                                           FrameRateConversion::Nearest, {}, &fromGraph, &reason),
            "Without the bin entry the shot is refused.");
    require(TrackerResults::footageReader(graph, trackerId, composition, FrameRate(25, 1), FrameRateConversion::Nearest,
                                          {{path, MediaTimebase{FrameRate(25, 1), frames}}}, &fromGraph, &reason),
            QStringLiteral("footageReader: %1").arg(reason));
    fromGraph.analysisHeight = 0;
    LumaFrameReader shifted;
    require(shifted.open(fromGraph, &error), QStringLiteral("Reader: %1").arg(error));
    require(shifted.sourceFrameOf(0) == 5 && shifted.sourceFrameOf(10) == 15, "The Time Offset shifts the frames.");
    TrackJob offsetJob = makeJob(frames - 5, MotionModel::TRS);
    offsetJob.rate = FrameRate(25, 1);
    const TrackRunResult viaGraph = run(offsetJob, shifted);
    const MotionMatrix startInverse = *scene.motion(5).inverse();
    double graphError = 0.0;
    for (std::int64_t f = 0; f < frames - 5; ++f) {
        graphError = std::max(graphError, cornerError(viaGraph.track.absoluteAt(f), scene.motion(f + 5) * startInverse));
    }
    require(viaGraph.computed == frames - 5 && graphError < 1.0,
            QStringLiteral("The shot at the tracker's Source is off by %1 px.").arg(graphError));
    std::printf("prores 422 HQ shot: read and tracked, %.2f px; as a Media node in a Composition clip %.2f px\n", offBy,
                graphError);
}

// The FFV1 file `input` copied into a QuickTime file whose track carries a
// display matrix (`clockwise` degrees), as phones write upright footage.
bool remuxRotated(const QString& input, const QString& output, int clockwise) {
    AVFormatContext* in = nullptr;
    const QByteArray inPath = input.toUtf8();
    const QByteArray outPath = output.toUtf8();
    if (avformat_open_input(&in, inPath.constData(), nullptr, nullptr) < 0 ||
        avformat_find_stream_info(in, nullptr) < 0) {
        return false;
    }
    AVFormatContext* out = nullptr;
    avformat_alloc_output_context2(&out, nullptr, "mov", outPath.constData());
    const int video = av_find_best_stream(in, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    bool ok = out && video >= 0;
    AVStream* stream = ok ? avformat_new_stream(out, nullptr) : nullptr;
    ok = ok && stream && avcodec_parameters_copy(stream->codecpar, in->streams[video]->codecpar) >= 0;
    if (ok) {
        stream->codecpar->codec_tag = 0;
        stream->time_base = in->streams[video]->time_base;
        AVPacketSideData* side = av_packet_side_data_new(&stream->codecpar->coded_side_data,
                                                         &stream->codecpar->nb_coded_side_data,
                                                         AV_PKT_DATA_DISPLAYMATRIX, 9 * sizeof(std::int32_t), 0);
        ok = side != nullptr;
        if (ok) {
            // av_display_rotation_set takes the clockwise angle.
            av_display_rotation_set(reinterpret_cast<std::int32_t*>(side->data), static_cast<double>(clockwise));
        }
    }
    ok = ok && avio_open(&out->pb, outPath.constData(), AVIO_FLAG_WRITE) >= 0 && avformat_write_header(out, nullptr) >= 0;
    AVPacket* packet = av_packet_alloc();
    while (ok && av_read_frame(in, packet) >= 0) {
        if (packet->stream_index == video) {
            packet->stream_index = 0;
            av_packet_rescale_ts(packet, in->streams[video]->time_base, stream->time_base);
            ok = av_interleaved_write_frame(out, packet) >= 0;
        }
        av_packet_unref(packet);
    }
    av_packet_free(&packet);
    ok = ok && av_write_trailer(out) >= 0;
    if (out) {
        if (out->pb) {
            avio_closep(&out->pb);
        }
        avformat_free_context(out);
    }
    avformat_close_input(&in);
    return ok;
}

// External shots: footage with a display matrix is analysed as the viewer
// shows it (upright), and a source without an exact rate (millisecond time
// base from the Qt probe) is still read sequentially, not with a seek per
// frame.
void testExternalShots() {
    QTemporaryDir dir;
    require(dir.isValid(), "No temporary directory.");
    const QString plain = dir.filePath(QStringLiteral("shot.mkv"));
    const QString turned = dir.filePath(QStringLiteral("phone.mov"));
    Scene scene;
    scene.motion = [](std::int64_t f) { return params(0.012 * f, -0.006 * f, 0.15 * f); };
    const int frames = 30;
    require(writeClip(plain, scene, frames, FrameRate(25, 1)), "Could not write the test clip.");
    require(remuxRotated(plain, turned, 90), "Could not write the rotated test clip.");
    const auto open = [&](LumaFrameReader* reader, const QString& path, int rotation) {
        LumaFrameReader::Options options;
        options.path = path;
        options.timelineRate = FrameRate(25, 1);
        options.sourceRate = FrameRate(25, 1);
        options.sourceFrameCount = frames;
        options.analysisHeight = 0;
        options.rotationDegrees = rotation;
        QString error;
        require(reader->open(options, &error), QStringLiteral("Reader: %1").arg(error));
    };
    LumaFrameReader upright;
    LumaFrameReader stored;
    open(&upright, turned, -1);
    open(&stored, turned, 0);
    require(upright.rotationDegrees() == 90 && upright.width() == Height && upright.height() == Width &&
                stored.rotationDegrees() == 0 && stored.width() == Width && upright.identity() != stored.identity(),
            QStringLiteral("A display matrix must turn the analysis picture (%1 deg, %2 x %3).")
                .arg(upright.rotationDegrees())
                .arg(upright.width())
                .arg(upright.height()));
    const std::optional<LumaImage> a = upright.luma(7);
    const std::optional<LumaImage> b = stored.luma(7);
    require(a && b, "Both readers must decode frame 7.");
    double worst = 0.0;
    for (int y = 0; y < a->height; ++y) {
        for (int x = 0; x < a->width; ++x) {
            // Clockwise: the shown (x, y) is the stored (y, h - 1 - x).
            worst = std::max(worst, static_cast<double>(std::abs(a->at(x, y) - b->at(y, b->height - 1 - x))));
        }
    }
    require(worst < 1e-6, QStringLiteral("The turned picture must be the stored one turned clockwise (%1).").arg(worst));

    // No exact rate: the Qt probe's millisecond ticks as the source time base.
    LumaFrameReader ticks;
    LumaFrameReader::Options options;
    options.path = plain;
    options.timelineRate = FrameRate(25, 1);
    options.sourceRate = FrameRate(1000, 1);
    options.sourceFrameCount = frames * 40;
    options.analysisHeight = 0;
    require(ticks.open(options), "Reader with millisecond ticks failed.");
    TrackJob job = makeJob(frames, MotionModel::TRS);
    job.rate = FrameRate(25, 1);
    const TrackRunResult result = run(job, ticks);
    const double error = trackError(result.track, scene, frames);
    require(ticks.seeks() <= 1 && error < 1.0,
            QStringLiteral("Millisecond ticks: %1 seeks, %2 px (must read sequentially).").arg(ticks.seeks()).arg(error));
    std::printf("external shots: display matrix 90 deg analysed upright; ms ticks %d seek(s), %.2f px\n", ticks.seeks(),
                error);
}

} // namespace

// The persistent pool behind parallelFor: every index exactly once, also
// for thousands of back-to-back calls, nested calls (run inline) and calls
// from several threads at once (one uses the pool, the others run alone).
void testParallelPool() {
    const auto sumOf = [](int count) {
        std::vector<std::atomic<int>> hits(static_cast<std::size_t>(count));
        parallelFor(count, [&](int begin, int end) {
            for (int i = begin; i < end; ++i) {
                hits[static_cast<std::size_t>(i)].fetch_add(1);
            }
        }, 4);
        bool once = true;
        for (const std::atomic<int>& hit : hits) {
            once = once && hit.load() == 1;
        }
        return once;
    };
    bool burst = true;
    for (int call = 0; call < 3000; ++call) {
        burst = burst && sumOf(1 + call % 700);
    }
    require(burst, "Back-to-back parallelFor calls must cover every index exactly once.");
    std::atomic<long long> nested{0};
    parallelFor(64, [&](int begin, int end) {
        for (int i = begin; i < end; ++i) {
            parallelFor(100, [&](int b, int e) { nested.fetch_add(e - b); }, 4);
        }
    }, 1);
    require(nested.load() == 6400, "A nested parallelFor runs inline and completes.");
    std::atomic<int> good{0};
    std::vector<std::thread> callers;
    for (int t = 0; t < 4; ++t) {
        callers.emplace_back([&] {
            bool ok = true;
            for (int call = 0; call < 500; ++call) {
                ok = ok && sumOf(97 + call % 300);
            }
            good.fetch_add(ok ? 1 : 0);
        });
    }
    for (std::thread& caller : callers) {
        caller.join();
    }
    require(good.load() == 4, "Concurrent callers must each get every index exactly once.");
    std::printf("parallel pool: 3000 bursts, nested, 4 concurrent callers ok\n");
}


// The real read path at production size: a 1080p ProRes 422 HQ shot read
// at 540p (the default analysis size), timed per frame. Prints only; the
// analysis itself is timed in camera_tracking_tests (testPerformance).
void testReaderSpeed() {
    QTemporaryDir dir;
    require(dir.isValid(), "No temporary directory.");
    const QString path = dir.filePath(QStringLiteral("hd.mov"));
    ExportFormat format;
    format.codec = ExportCodec::ProRes422HQ;
    format.container = QStringLiteral("mov");
    format.resolution = QSize(1920, 1080);
    format.bitDepth = 10;
    format = format.normalized();
    FFmpegVideoEncoder encoder;
    QString error;
    require(encoder.open(path, format, FrameRate(25, 1), false, &error), QStringLiteral("encoder: %1").arg(error));
    const int frames = 24;
    std::mt19937 random(7);
    QImage texture(1920, 1080, QImage::Format_RGBA8888);
    for (int y = 0; y < 1080; ++y) {
        uchar* row = texture.scanLine(y);
        for (int x = 0; x < 1920; ++x) {
            const int v = static_cast<int>(random() % 256);
            row[4 * x] = row[4 * x + 1] = row[4 * x + 2] = static_cast<uchar>(v);
            row[4 * x + 3] = 255;
        }
    }
    for (int f = 0; f < frames; ++f) {
        const QImage shifted = texture.copy(f * 4, 0, 1920, 1080);
        require(encoder.encodeVideoFrame(shifted, f, &error), QStringLiteral("encode: %1").arg(error));
    }
    require(encoder.finish(&error), "finish");
    LumaFrameReader reader;
    LumaFrameReader::Options options;
    options.path = path;
    options.timelineRate = FrameRate(25, 1);
    options.sourceRate = FrameRate(25, 1);
    options.sourceFrameCount = frames;
    options.analysisHeight = 540;
    require(reader.open(options, &error), QStringLiteral("reader: %1").arg(error));
    const auto started = std::chrono::steady_clock::now();
    for (int f = 0; f < frames; ++f) {
        require(reader.luma(f).has_value(), "frame");
    }
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
    std::printf("reader: ProRes 422 HQ 1080p -> %dx%d luma: %.1f ms/frame (%d seeks)\n", reader.width(),
                reader.height(), ms / frames, reader.seeks());

    // Read-ahead: the same pictures, decoded while the analysis works. The
    // analysis is stood in for by a busy wait of the measured decode time.
    const auto work = [](double milliseconds) {
        const auto until = std::chrono::steady_clock::now() + std::chrono::duration<double, std::milli>(milliseconds);
        while (std::chrono::steady_clock::now() < until) {
        }
    };
    const double analysis = ms / frames;
    const auto timed = [&](TrackFrameSource& source, std::vector<LumaImage>* pictures) {
        const auto start = std::chrono::steady_clock::now();
        for (int f = 0; f < frames; ++f) {
            std::optional<LumaImage> picture = source.luma(f);
            require(picture.has_value(), "frame");
            pictures->push_back(std::move(*picture));
            work(analysis);
        }
        return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    };
    auto direct = std::make_unique<LumaFrameReader>();
    require(direct->open(options, &error), "reader");
    std::vector<LumaImage> plain;
    const double serial = timed(*direct, &plain);
    auto wrapped = std::make_unique<LumaFrameReader>();
    require(wrapped->open(options, &error), "reader");
    PrefetchFrameSource ahead(std::move(wrapped));
    std::vector<LumaImage> overlapped;
    const double parallel = timed(ahead, &overlapped);
    bool same = plain.size() == overlapped.size();
    for (std::size_t i = 0; same && i < plain.size(); ++i) {
        same = plain[i].pixels == overlapped[i].pixels;
    }
    require(same && ahead.prefetched() == frames - 1, "Read-ahead must hand out the same pictures, all but the first ahead.");
    // A jump back and a jump ahead: read directly, still the same pictures.
    require(ahead.luma(3)->pixels == plain[3].pixels && ahead.luma(20)->pixels == plain[20].pixels &&
                ahead.luma(21)->pixels == plain[21].pixels,
            "Jumps must read the right pictures.");
    std::printf("reader: decode + %.1f ms analysis per frame: %.1f ms serial, %.1f ms with read-ahead (%.0f %%)\n",
                analysis, serial / frames, parallel / frames, 100.0 * parallel / serial);
    check(parallel < 0.85 * serial, QStringLiteral("read-ahead overlaps decoding (%1 vs %2 ms)").arg(parallel).arg(serial));
}


int main(int argc, char** argv) {
    QGuiApplication app(argc, argv);
    testReaderSpeed();
    testParallelPool();
    testMatrices();
    testTrackModel();
    testRobustFit();
    testSyntheticMotion();
    testStaticImage();
    testSceneCut();
    testDarkFrames();
    testFrameRates();
    testCache();
    testKeyReduction();
    testTransformKernel();
    testGraphPorts();
    testMergeMotion();
    testResultsAndMarkers();
    testFileAnalysis();
    testProResShot();
    testExternalShots();
    return fxtest::finish("tracking_tests");
}
