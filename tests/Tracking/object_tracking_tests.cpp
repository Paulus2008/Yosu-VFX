// Object Tracker (3D): the solve of rigid objects before a camera (a turning
// box, a flat sign, with noise and outliers) against their known motion, the
// alignment to an object, the analysis on ray-cast pictures through a mask, masks
// that read footage, and the 3D Track inputs of meshes, texts, lights and cards
// in the graph. No GPU.

#include "Support/TestCheck.h"
#include "App/Tracking/CameraTrackResults.h"
#include "backend/Effects/Catalog/EffectCatalog.h"
#include "backend/Effects/Stack/EffectStack.h"
#include "backend/FrameAnalysis/FootageMask.h"
#include "backend/Scene3D/Graph/SceneEvaluator.h"
#include "backend/Scene3D/Graph/SceneParameters.h"
#include "backend/Scene3D/Graph/SceneRecipe.h"
#include "backend/Scene3D/Import/SceneAssetCache.h"
#include "backend/Tracking/Camera/CameraAlignment.h"
#include "backend/Tracking/Camera/CameraGeometry.h"
#include "backend/Tracking/Camera/CameraSolver.h"
#include "backend/Tracking/Camera/CameraTrackAnalyzer.h"
#include "backend/Tracking/Camera/CameraTrackBinding.h"
#include "backend/Tracking/Camera/CameraTrackerParameters.h"
#include "backend/Tracking/Camera/EpipolarGeometry.h"

#include <QGuiApplication>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <functional>
#include <vector>

using fxtest::check;
using fxtest::require;
using namespace CameraGeometry;
using CameraTrackBinding::Placement;

namespace {

constexpr double Pi = 3.14159265358979323846;

class Noise final {
public:
    explicit Noise(std::uint64_t seed) : random_(seed) {}
    double uniform() { return static_cast<double>(random_.next() >> 11) / 9007199254740992.0; }
    double gaussian() {
        const double a = std::max(1e-12, uniform());
        const double b = uniform();
        return std::sqrt(-2.0 * std::log(a)) * std::cos(2.0 * Pi * b);
    }

private:
    EpipolarGeometry::Random random_;
};

// An object in the world of the scene, filmed by the camera of a scene without
// one: 0 0 5, 35 mm.
struct Shot {
    int frames = 48;
    int width = 960;
    int height = 540;
    std::vector<V3> points; // of the object
    std::function<Placement(int frame)> object;
    std::function<bool(const V3& point, const Placement& object)> visible;

    Intrinsics lens() const { return intrinsicsOf(CameraLens{}, width, height); }
    static Pose camera() {
        CameraTrackFrame frame;
        frame.position = {0.0, 0.0, 5.0};
        return fromTrackFrame(frame);
    }
};

V3 placed(const Placement& placement, const V3& point) { return placement.rotation * point + placement.position; }

FeatureTrackCache observe(const Shot& shot, double pixelNoise, double outliers) {
    Noise noise(21);
    FeatureTrackCache cache;
    cache.width = shot.width;
    cache.height = shot.height;
    const Intrinsics lens = shot.lens();
    const Pose camera = Shot::camera();
    for (int f = 0; f < shot.frames; ++f) {
        FeatureFrame frame;
        frame.frame = f;
        frame.key = 500 + static_cast<std::uint64_t>(f);
        frame.flags = f == 0 ? CameraTrackFlags::SegmentStart : 0U;
        const Placement object = shot.object(f);
        for (std::size_t i = 0; i < shot.points.size(); ++i) {
            double u = 0.0;
            double v = 0.0;
            if (!shot.visible(shot.points[i], object) ||
                !lens.project(camera.toCamera(placed(object, shot.points[i])), &u, &v)) {
                continue;
            }
            u += pixelNoise * noise.gaussian();
            v += pixelNoise * noise.gaussian();
            if (noise.uniform() < outliers) {
                u += 12.0 + 20.0 * noise.uniform();
                v -= 15.0 * noise.uniform();
            }
            frame.points.push_back({static_cast<std::int32_t>(i), static_cast<float>(u), static_cast<float>(v)});
        }
        cache.frames.push_back(std::move(frame));
    }
    cache.nextId = static_cast<std::int32_t>(shot.points.size());
    return cache;
}

// Points on the six faces of a box, visible from the camera's side.
Shot boxShot() {
    Shot shot;
    Noise noise(4);
    const V3 half{0.5, 0.35, 0.4};
    for (int i = 0; i < 240; ++i) {
        const int axis = i % 3;
        const double side = (i / 3) % 2 ? 1.0 : -1.0;
        V3 p{(2.0 * noise.uniform() - 1.0) * half.x, (2.0 * noise.uniform() - 1.0) * half.y,
             (2.0 * noise.uniform() - 1.0) * half.z};
        (axis == 0 ? p.x : axis == 1 ? p.y : p.z) = side * (axis == 0 ? half.x : axis == 1 ? half.y : half.z);
        shot.points.push_back(p);
    }
    shot.object = [](int frame) {
        const double t = frame / 47.0;
        return Placement{CameraGeometry::eulerRotation({12.0 * std::sin(3.0 * t), -30.0 + 75.0 * t, 6.0 * t}, 0),
                         {-0.6 + 1.1 * t, 0.2 * std::sin(4.0 * t), 1.5 - 1.2 * t}};
    };
    shot.visible = [half](const V3& p, const Placement& object) {
        const V3 normal = std::abs(std::abs(p.x) - half.x) < 1e-9   ? V3{p.x > 0 ? 1.0 : -1.0, 0, 0}
                          : std::abs(std::abs(p.y) - half.y) < 1e-9 ? V3{0, p.y > 0 ? 1.0 : -1.0, 0}
                                                                    : V3{0, 0, p.z > 0 ? 1.0 : -1.0};
        return dot(object.rotation * normal, V3{0, 0, 5} - placed(object, p)) > 0.05;
    };
    return shot;
}

Shot signShot() {
    Shot shot;
    Noise noise(9);
    for (int i = 0; i < 90; ++i) {
        shot.points.push_back({1.4 * noise.uniform() - 0.7, 0.9 * noise.uniform() - 0.45, 0.0});
    }
    shot.object = [](int frame) {
        const double t = frame / 47.0;
        return Placement{CameraGeometry::eulerRotation({-10.0 + 25.0 * t, 40.0 - 75.0 * t, 8.0 * t}, 0),
                         {0.5 - 0.9 * t, 0.15 * t, 1.8 - 0.8 * t}};
    };
    shot.visible = [](const V3&, const Placement&) { return true; };
    return shot;
}

double degreesBetween(const M3& a, const M3& b) {
    const M3 d = a.transposed() * b;
    return std::acos(std::clamp((d(0, 0) + d(1, 1) + d(2, 2) - 1.0) / 2.0, -1.0, 1.0)) * 180.0 / Pi;
}

// The largest error of the motion since the first frame, carried by the
// tracked object against the true one: degrees, metres at the object's middle.
struct MotionError {
    double degrees = 0.0;
    double metres = 0.0;
    int solved = 0;
};
MotionError motionError(const CameraTrackData& data, const Shot& shot, const Placement& truthFirst) {
    MotionError error;
    const Placement camera = CameraTrackBinding::defaultCameraPlacement();
    const CameraTrackFrame* first = data.solvedAt(0);
    require(first != nullptr, "the first frame is solved");
    const Placement start = camera * CameraTrackBinding::placementOf(*first).inverse();
    for (int f = 0; f < shot.frames; ++f) {
        const CameraTrackFrame* frame = data.solvedAt(f);
        if (!frame) {
            continue;
        }
        ++error.solved;
        const Placement moved = camera * CameraTrackBinding::placementOf(*frame).inverse() * start.inverse();
        const Placement truth = shot.object(f) * truthFirst.inverse();
        error.degrees = std::max(error.degrees, degreesBetween(moved.rotation, truth.rotation));
        error.metres = std::max(error.metres, norm(placed(moved, truthFirst.position) - placed(truth, truthFirst.position)));
    }
    return error;
}

// The scale is that of two known points.
CameraAlignSettings alignTo(const Shot& shot, const CameraTrackData& raw) {
    CameraAlignSettings align;
    align.object = true;
    align.ground = CameraGroundMode::Off;
    double longest = 0.0;
    for (const CameraTrackPoint& a : raw.points) {
        for (const CameraTrackPoint& b : raw.points) {
            const double distance = norm(shot.points[static_cast<std::size_t>(a.id)] - shot.points[static_cast<std::size_t>(b.id)]);
            if (distance > longest) {
                longest = distance;
                align.scaleA = a.id;
                align.scaleB = b.id;
                align.scaleDistance = distance;
            }
        }
    }
    return align;
}

void testSolver() {
    struct Case {
        const char* name;
        Shot shot;
        double degrees;
        double metres;
    };
    for (const Case& test : {Case{"box", boxShot(), 1.0, 0.04}, Case{"flat sign", signShot(), 1.5, 0.05}}) {
        const FeatureTrackCache features = observe(test.shot, 0.2, 0.05);
        const auto start = std::chrono::steady_clock::now();
        const CameraTrackData raw = solveCameraTrack(features, {}, FrameRate(24, 1));
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
        const CameraTrackData solved = alignCameraTrack(raw, alignTo(test.shot, raw));
        const MotionError error = motionError(solved, test.shot, test.shot.object(0));
        std::printf("%s: %d of %d frames, %.3f deg, %.4f m, %.2f px, %.0f ms\n", test.name, error.solved,
                    test.shot.frames, error.degrees, error.metres, solved.error, ms);
        check(error.solved == test.shot.frames, QStringLiteral("%1: every frame is solved").arg(test.name));
        check(error.degrees < test.degrees && error.metres < test.metres,
              QStringLiteral("%1: 6-DoF motion against the truth (%2 deg, %3 m)")
                  .arg(test.name).arg(error.degrees).arg(error.metres));
        check(!solved.segments.front().nodal, QStringLiteral("%1: solved with parallax").arg(test.name));
    }
}

void testHomography() {
    const Shot shot = signShot();
    const Intrinsics lens = shot.lens();
    const Pose camera = Shot::camera();
    std::vector<EpipolarGeometry::Match> matches;
    for (const V3& p : shot.points) {
        double u = 0.0;
        double v = 0.0;
        EpipolarGeometry::Match m;
        lens.project(camera.toCamera(placed(shot.object(0), p)), &u, &v);
        lens.normalize(u, v, &m.x0, &m.y0);
        lens.project(camera.toCamera(placed(shot.object(20), p)), &u, &v);
        lens.normalize(u, v, &m.x1, &m.y1);
        matches.push_back(m);
    }
    const EpipolarGeometry::EpipolarFit fit = EpipolarGeometry::fitHomography(matches, 1e-4);
    check(fit.ok && fit.inlierCount == static_cast<int>(matches.size()), "a homography explains a flat object");
    // In camera space: the motion of the sign between the two frames.
    const Placement k{camera.rotation, camera.translation};
    const Placement motion = k * shot.object(20) * shot.object(0).inverse() * k.inverse();
    double best = 1e9;
    const std::vector<Pose> poses = EpipolarGeometry::decomposeHomography(fit.matrix, matches, fit.inliers);
    for (const Pose& pose : poses) {
        best = std::min(best, degreesBetween(pose.rotation, motion.rotation) +
                                  norm(normalized(pose.translation) - normalized(motion.position)));
    }
    check(poses.size() == 2 && best < 1e-3, QStringLiteral("one of its two decompositions is the motion (%1)").arg(best));
    std::vector<EpipolarGeometry::Match> still = matches;
    for (EpipolarGeometry::Match& m : still) {
        m.x1 = m.x0;
        m.y1 = m.y0;
    }
    const EpipolarGeometry::EpipolarFit none = EpipolarGeometry::fitHomography(still, 1e-4);
    check(EpipolarGeometry::decomposeHomography(none.matrix, still, none.inliers).empty(), "no motion: no baseline");
    check(!EpipolarGeometry::fitHomography({matches.begin(), matches.begin() + 7}, 1e-4).ok, "too few matches: no fit");
}

void testAlignment() {
    const Shot shot = boxShot();
    const CameraTrackData raw = solveCameraTrack(observe(shot, 0.1, 0.0), {}, FrameRate(24, 1));
    CameraAlignSettings align;
    align.object = true;
    align.ground = CameraGroundMode::Off;
    align.objectDistance = 3.0;
    const CameraTrackData solved = alignCameraTrack(raw, align);
    const CameraTrackFrame* first = solved.solvedAt(0);
    require(first != nullptr, "aligned");
    check(std::abs(norm(positionOf(*first)) - 3.0) < 1e-6 && degreesBetween(rotationOf(*first), M3()) < 1e-6,
          "the object lies at its distance, with the camera's axes at the first frame");
    align.origin = raw.points[5].id;
    const CameraTrackPoint* origin = alignCameraTrack(raw, align).point(raw.points[5].id);
    check(origin && std::abs(origin->position[0]) + std::abs(origin->position[1]) + std::abs(origin->position[2]) < 1e-9,
          "a marked point becomes the origin");
    align.origin = 999999;
    QStringList notes;
    alignCameraTrack(raw, align, &notes);
    check(notes.size() == 1, "a point that was not solved is reported");
    CameraAlignSettings camera;
    CameraAlignSettings object = camera;
    object.object = true;
    check(camera.hash() != object.hash(), "an object's alignment has a key of its own");
}

// --- pictures ----------------------------------------------------------------

float cell(int x, int y, int z, std::uint32_t seed) {
    std::uint32_t h = static_cast<std::uint32_t>(x) * 374761393U + static_cast<std::uint32_t>(y) * 668265263U +
                      static_cast<std::uint32_t>(z) * 1274126177U + seed * 2246822519U;
    h = (h ^ (h >> 13)) * 1274126177U;
    return static_cast<float>((h ^ (h >> 16)) & 0xFFFFFFU) / 16777215.0F;
}

float solidNoise(const V3& p, double size, std::uint32_t seed) {
    const V3 q = p * (1.0 / size);
    const int x = static_cast<int>(std::floor(q.x));
    const int y = static_cast<int>(std::floor(q.y));
    const int z = static_cast<int>(std::floor(q.z));
    const auto ease = [](double t) { return t * t * (3.0 - 2.0 * t); };
    const double fx = ease(q.x - x);
    const double fy = ease(q.y - y);
    const double fz = ease(q.z - z);
    double sum = 0.0;
    for (int i = 0; i < 8; ++i) {
        sum += static_cast<double>(cell(x + (i & 1), y + ((i >> 1) & 1), z + (i >> 2), seed)) * (i & 1 ? fx : 1.0 - fx) *
               (i & 2 ? fy : 1.0 - fy) * (i & 4 ? fz : 1.0 - fz);
    }
    return static_cast<float>(sum);
}

// A textured box turning before a textured wall that stands still.
class BoxPictures final : public TrackFrameSource {
public:
    BoxPictures(const Shot& shot, int frames) : lens_(shot.lens()) {
        for (int f = 0; f < frames; ++f) {
            render(shot, f);
        }
    }
    // How far the surface of the box is from the camera at a pixel of the first
    // frame; 0 beside it.
    double distance(int x, int y) const { return distances_[static_cast<std::size_t>(y * pictures_[0].width + x)]; }
    std::optional<LumaImage> luma(std::int64_t frame) override { return pictures_[static_cast<std::size_t>(frame)]; }
    std::int64_t sourceFrameOf(std::int64_t frame) const override { return frame; }
    std::uint64_t identity() const override { return 0xB0C5; }
    const std::vector<float>& mask(std::int64_t frame) const { return masks_[static_cast<std::size_t>(frame)]; }

private:
    void render(const Shot& shot, int f) {
        const V3 half{0.5, 0.35, 0.4};
        const Placement back = shot.object(f).inverse();
        const V3 eye = placed(back, {0, 0, 5});
        LumaImage picture(shot.width, shot.height);
        std::vector<float> mask;
        for (int y = 0; y < shot.height; ++y) {
            for (int x = 0; x < shot.width; ++x) {
                const V3 view{(x - lens_.cx) / lens_.fx, -(y - lens_.cy) / lens_.fy, -1.0};
                const V3 ray = back.rotation * view;
                double enter = 0.0;
                double leave = 1e9;
                for (int axis = 0; axis < 3; ++axis) {
                    const double a = (-half[axis] - eye[axis]) / ray[axis];
                    const double b = (half[axis] - eye[axis]) / ray[axis];
                    enter = std::max(enter, std::min(a, b));
                    leave = std::min(leave, std::max(a, b));
                }
                const bool hit = enter > 0.0 && enter < leave;
                const V3 at = hit ? eye + ray * enter : view * 9.0;
                const double size = hit ? 0.07 : 0.25;
                picture.at(x, y) = 0.1F + 0.5F * solidNoise(at, size, hit ? 1U : 2U) + 0.3F * solidNoise(at, 0.5 * size, 3U);
                mask.push_back(hit ? 1.0F : 0.0F);
                if (f == 0) {
                    distances_.push_back(hit ? enter * norm(view) : 0.0);
                }
            }
        }
        pictures_.push_back(std::move(picture));
        masks_.push_back(std::move(mask));
    }

    Intrinsics lens_;
    std::vector<LumaImage> pictures_;
    std::vector<std::vector<float>> masks_;
    std::vector<double> distances_;
};

void testPictures() {
    Shot shot = boxShot();
    shot.width = 640;
    shot.height = 360;
    shot.frames = 30;
    BoxPictures pictures(shot, shot.frames);
    const EffectDefinition* node = EffectCatalog::instance().find(QStringLiteral("scene3d.objectTracker"));
    require(node != nullptr, "the Object Tracker is in the catalog");
    const std::vector<float> values = node->normalizedValues({});
    CameraTrackJob job;
    job.features.lastFrame = shot.frames - 1;
    job.features.settings = CameraTrackerSettings::features(values);
    job.features.mask = [&](std::int64_t frame, int, int) { return pictures.mask(frame); };
    job.features.maskKey = [](std::int64_t frame) { return static_cast<std::uint64_t>(frame) + 1; };
    job.solve = CameraTrackerSettings::solve(values);
    job.align = CameraTrackerSettings::alignObject(values);
    check(job.features.settings.insideMask, "features are followed inside the mask");
    const auto start = std::chrono::steady_clock::now();
    CameraTrackRunResult run = runCameraTrackAnalysis(job, pictures, nullptr, {});
    const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - start).count();
    // One known distance gives the scale: the median over the first frame.
    const CameraTrackFrame* first = run.analysis.solve.solvedAt(0);
    require(first != nullptr, "the pictures are solved");
    std::vector<double> ratios;
    for (const FeatureObservation& point : run.analysis.features.frames[0].points) {
        const CameraTrackPoint* solved = run.analysis.solve.point(point.id);
        const double truth = pictures.distance(static_cast<int>(std::lround(point.x)), static_cast<int>(std::lround(point.y)));
        if (solved && truth > 0.0) {
            ratios.push_back(truth / norm(V3{solved->position[0], solved->position[1], solved->position[2]} - positionOf(*first)));
        }
    }
    std::sort(ratios.begin(), ratios.end());
    job.align.objectDistance *= ratios[ratios.size() / 2];
    check(realignCameraTrack(&run.analysis, job.align), "the object is scaled without a new solve");
    const MotionError error = motionError(run.analysis.solve, shot, shot.object(0));
    std::printf("pictures: %d of %d frames, %.3f deg, %.4f m, %.2f px, %.1f ms a frame\n", error.solved, shot.frames,
                error.degrees, error.metres, run.analysis.solve.error, ms / shot.frames);
    check(error.solved == shot.frames && error.degrees < 2.5 && error.metres < 0.12,
          QStringLiteral("the box is followed before a still wall (%1 deg, %2 m)").arg(error.degrees).arg(error.metres));
    bool inside = true;
    for (const FeatureFrame& frame : run.analysis.features.frames) {
        for (const FeatureObservation& point : frame.points) {
            inside = inside && pictures.mask(frame.frame)[static_cast<std::size_t>(std::lround(point.y)) * 640U +
                                                          static_cast<std::size_t>(std::lround(point.x))] > 0.5F;
        }
    }
    check(inside, "no feature outside the mask");
}

// --- graph -------------------------------------------------------------------

struct Graph {
    EffectStack stack;

    int add(const char* id) {
        EffectInstance instance = EffectStack::instanceOf(QString::fromLatin1(id));
        require(!instance.effectId.isEmpty(), QStringLiteral("%1 exists").arg(QLatin1String(id)));
        return stack.instances()[static_cast<std::size_t>(stack.addUnconnected(std::move(instance)))].nodeId;
    }
    void set(int node, int index, float value) {
        std::vector<float> values = EffectCatalog::instance().find(at(node).effectId)->normalizedValues(at(node).values);
        values[static_cast<std::size_t>(index)] = value;
        stack.setValues(stack.indexOfNode(node), std::move(values));
    }
    const EffectInstance& at(int node) const { return stack.instances()[static_cast<std::size_t>(stack.indexOfNode(node))]; }

    static EffectContext context(qint64 frame) {
        EffectContext context;
        context.totalFrames = 100;
        context.frame = frame;
        context.sourceFrame = frame;
        context.pictureAspect = 16.0F / 9.0F;
        return context;
    }
    std::shared_ptr<const SceneRecipe> recipe(qint64 frame) const {
        const EffectChain chain = stack.chain(context(frame));
        return chain.media().empty() ? nullptr : chain.media()[0].scene;
    }
    // Where the origin of the only generator of `op` lies in the picture's scene;
    // nullopt: it does not show.
    std::optional<Placement> place(qint64 frame) const {
        const std::shared_ptr<const SceneRecipe> scene = recipe(frame);
        require(scene != nullptr, "the graph renders a scene");
        SceneAssetCache assets;
        const SceneEvaluation evaluation = evaluateRecipe(*scene, assets, {});
        const std::vector<Mat4> world = evaluateWorld(*evaluation.scene);
        for (std::size_t n = 0; n < evaluation.scene->nodeCount(); ++n) {
            if (evaluation.scene->parent[n] < 0 && evaluation.scene->kind[n] != SceneNodeKind::Camera) {
                Placement result;
                for (int r = 0; r < 3; ++r) {
                    for (int c = 0; c < 3; ++c) {
                        result.rotation(r, c) = static_cast<double>(world[n].at(r, c));
                    }
                }
                result.position = {static_cast<double>(world[n].at(0, 3)), static_cast<double>(world[n].at(1, 3)),
                                   static_cast<double>(world[n].at(2, 3))};
                return result;
            }
        }
        return std::nullopt;
    }
};

double apart(const Placement& a, const Placement& b) {
    return norm(a.position - b.position) + degreesBetween(a.rotation, b.rotation) * Pi / 180.0;
}

// The solve a perfect tracker gives for `object`, filmed by `camera`.
std::shared_ptr<const CameraTrackAnalysis> perfect(const std::function<Placement(int)>& object, const Placement& camera) {
    CameraTrackAnalysis analysis;
    analysis.solve.width = 960;
    analysis.solve.height = 540;
    for (int f = 0; f < 12; ++f) {
        const Placement seen = object(f).inverse() * camera;
        CameraTrackFrame frame;
        frame.frame = f;
        frame.flags = f == 7 ? CameraTrackFlags::Blurred : CameraTrackFlags::Solved;
        frame.rotation = seen.rotation.m;
        frame.position = {seen.position.x, seen.position.y, seen.position.z};
        analysis.solve.frames.push_back(frame);
    }
    analysis.solve.segments.push_back({0, 11, true, 0.2, 4, 40, false});
    analysis.raw = analysis.solve;
    return std::make_shared<const CameraTrackAnalysis>(analysis);
}

// What the nodes got later lies behind the values of the 3D track: those of older
// projects keep their places.
void testOlderValues() {
    for (const auto& [id, link] : {std::pair{"scene3d.mesh", SceneValues::MeshTrackLink}, std::pair{"scene3d.light", SceneValues::LightTrackLink}}) {
        const EffectDefinition* definition = EffectCatalog::instance().find(QLatin1String(id));
        require(definition != nullptr, QLatin1String(id));
        std::vector<float> older = definition->completedValues({});
        older.resize(static_cast<std::size_t>(link + TrackLinkValues::Count));
        older[static_cast<std::size_t>(link + TrackLinkValues::Mode)] = 1.0F;
        older[static_cast<std::size_t>(link + TrackLinkValues::OffsetZ)] = 0.25F;
        const std::vector<float> values = definition->completedValues(older);
        int at = 0;
        for (const EffectParameter& parameter : definition->parameters()) {
            if (parameter.id == QLatin1String("trackLink")) {
                check(at == link && values[static_cast<std::size_t>(at)] == 1.0F, QStringLiteral("%1: the track mode keeps its place").arg(QLatin1String(id)));
            } else if (parameter.id == QLatin1String("materials")) {
                check(values[static_cast<std::size_t>(at)] == 1.0F, "an older mesh keeps the material of its node");
            } else if (parameter.id == QLatin1String("environmentShadows")) {
                check(values[static_cast<std::size_t>(at)] == 0.0F, "an older environment casts no shadows");
            }
            at += parameter.floatCount();
        }
    }
}

void testGraph() {
    const auto object = boxShot().object;
    const Placement camera = CameraTrackBinding::defaultCameraPlacement();
    struct Follower {
        const char* id;
        int port;
        int link;
    };
    for (const Follower& follower : {
             Follower{"scene3d.mesh", EffectPorts::Main, SceneValues::MeshTrackLink},
                                     Follower{"scene3d.text", EffectPorts::Main, SceneValues::TextFloats},
                                     Follower{"scene3d.card", EffectPorts::Motion, SceneValues::CardFloats},
                                     Follower{"scene3d.light", EffectPorts::Motion, SceneValues::LightTrackLink}}) {
        const QString name = QLatin1String(follower.id);
        Graph graph;
        const int node = graph.add(follower.id);
        const int tracker = graph.add("scene3d.objectTracker");
        const int render = graph.add("scene3d.render");
        if (name == QLatin1String("scene3d.mesh")) {
            graph.set(node, SceneValues::MeshSource, static_cast<float>(SceneValues::MeshSourceKind::Cube));
        }
        if (name == QLatin1String("scene3d.card")) {
            require(graph.stack.connect(EffectStack::MediaIn, node, EffectPorts::Main), "a card wears a picture");
        }
        require(graph.stack.connect(node, render) && graph.stack.connect(render, EffectStack::MediaOut), name + ": rendered");
        graph.set(node, SceneValues::TranslateX, 0.25F);
        graph.set(node, SceneValues::RotateY, 20.0F);
        const std::uint64_t alone = graph.recipe(3)->hash;
        const std::optional<Placement> shown = graph.place(3);
        require(shown.has_value(), name + ": shows");
        const Placement own = *shown;
        require(graph.stack.connect(tracker, node, follower.port), name + ": takes a 3D track");
        check(graph.recipe(3)->hash == alone, name + ": a tracker that has solved nothing changes nothing");
        graph.stack.setCameraTrack(graph.stack.indexOfNode(tracker), perfect(object, camera));

        double worst = 0.0;
        for (const int frame : {0, 3, 11}) {
            worst = std::max(worst, apart(graph.place(frame).value(), object(frame) * own));
        }
        check(worst < 1e-3, QStringLiteral("%1: moves with the object (%2)").arg(name).arg(worst));
        check(!graph.place(7), name + ": does not show where the object is lost");
        const std::shared_ptr<const SceneRecipe> viewed = graph.stack.sceneOfNode(Graph::context(7), node);
        check(viewed && viewed->nodes.front().enabled, name + ": the 3D view holds it there");
        check(viewed && viewed->nodes.front().values[SceneValues::TranslateX] == 0.25F &&
                  viewed->nodes.front().graphNode == node && viewed->nodes.back().graphNode == -1,
              name + ": its own values stay those the handles edit");

        graph.set(node, follower.link + TrackLinkValues::OffsetY, 0.5F);
        const Placement up{M3(), {0.0, 0.5, 0.0}};
        check(apart(graph.place(3).value(), object(3) * up * own) < 1e-3, name + ": the offset lies along the object's axes");
        graph.set(node, follower.link + TrackLinkValues::OffsetY, 0.0F);
        graph.set(node, follower.link + TrackLinkValues::Mode, static_cast<float>(TrackLinkValues::Stabilize));
        check(apart(graph.place(0).value(), own) < 1e-3 &&
                  apart(graph.place(3).value(), object(0) * object(3).inverse() * own) < 1e-3,
              name + ": Stabilize takes the motion back");
        graph.stack.setEnabled(graph.stack.indexOfNode(tracker), false);
        check(graph.recipe(3)->hash == alone, name + ": a tracker that is off changes nothing");
    }
}

void testCameras() {
    // Filmed by a Camera 3D that stands elsewhere.
    const auto object = boxShot().object;
    const Placement place{CameraGeometry::eulerRotation({-8.0, 25.0, 0.0}, 0), {2.0, 1.0, 6.0}};
    Graph graph;
    const int mesh = graph.add("scene3d.mesh");
    const int camera = graph.add("scene3d.camera");
    const int merge = graph.add("scene3d.merge");
    const int render = graph.add("scene3d.render");
    const int tracker = graph.add("scene3d.objectTracker");
    graph.set(mesh, SceneValues::MeshSource, static_cast<float>(SceneValues::MeshSourceKind::Cube));
    for (const auto& [index, value] : std::vector<std::pair<int, float>>{{SceneValues::TranslateX, 2.0F},
                                                                       {SceneValues::TranslateY, 1.0F},
                                                                       {SceneValues::TranslateZ, 6.0F},
                                                                       {SceneValues::RotateX, -8.0F},
                                                                       {SceneValues::RotateY, 25.0F},
                                                                       {SceneValues::FocalLength, 50.0F}}) {
        graph.set(camera, index, value);
    }
    require(graph.stack.connect(mesh, merge) && graph.stack.connect(camera, merge, EffectPorts::Second) &&
                graph.stack.connect(merge, render) && graph.stack.connect(render, EffectStack::MediaOut) &&
                graph.stack.connect(tracker, mesh, EffectPorts::Main) &&
                graph.stack.connect(camera, tracker, EffectPorts::Second),
            "a camera films the tracked object");
    check(!graph.stack.connect(mesh, tracker, EffectPorts::Second), "only a camera goes into Camera");
    graph.stack.setCameraTrack(graph.stack.indexOfNode(tracker), perfect(object, place));
    check(apart(graph.place(4).value(), object(4)) < 1e-3, "the object stands where its camera saw it");

    TimelineClip clip;
    clip.durationFrames = 12;
    CameraTrackJob job;
    require(CameraTrackResults::buildJob(graph.stack, tracker, clip, FrameRate(24, 1), 16.0F / 9.0F, {}, &job), "a job");
    check(std::abs(job.solve.focalMm / job.solve.filmbackWidthMm - 50.0 / 36.0) < 1e-6 &&
              std::abs(job.solve.pixelAspect - 1.0) < 1e-4 && !job.solve.solveFocal && job.align.object,
          "the solve takes the lens of the camera");
    check(CameraTrackResults::isRead(graph.stack, tracker) &&
              CameraTrackResults::pointValue(graph.at(tracker), CameraTrackerValues::OriginPoint) ==
                  ObjectTrackerValues::OriginPoint &&
              CameraTrackResults::pointValue(graph.at(tracker), CameraTrackerValues::GroundA) == -1,
          "the panel knows the points of an object");

    // The track of the camera itself, in a scene it does not film.
    Graph shot;
    const int text = shot.add("scene3d.text");
    const int solve = shot.add("scene3d.cameraTracker");
    const int out = shot.add("scene3d.render");
    require(shot.stack.connect(text, out) && shot.stack.connect(out, EffectStack::MediaOut) &&
                shot.stack.connect(solve, text, EffectPorts::Main),
            "a text follows a camera track");
    const Placement still = shot.place(0).value();
    const auto world = [](int) { return Placement{}; };
    const auto path = [](int f) {
        return Placement{CameraGeometry::eulerRotation({0.0, 2.0 * f, 0.0}, 0), {0.1 * f, 1.7, 4.0}};
    };
    CameraTrackAnalysis filmed = *perfect(world, {});
    for (CameraTrackFrame& frame : filmed.solve.frames) {
        const Placement p = path(static_cast<int>(frame.frame));
        frame.rotation = p.rotation.m;
        frame.position = {p.position.x, p.position.y, p.position.z};
    }
    shot.stack.setCameraTrack(shot.stack.indexOfNode(solve), std::make_shared<const CameraTrackAnalysis>(filmed));
    const Placement defaultCamera = CameraTrackBinding::defaultCameraPlacement();
    check(apart(shot.place(5).value(), defaultCamera * path(5).inverse() * still) < 1e-3,
          "before the still default camera, a text stands in the filmed world");
    const int follows = shot.add("scene3d.camera");
    const int both = shot.add("scene3d.merge");
    require(shot.stack.connect(text, both) && shot.stack.connect(follows, both, EffectPorts::Second) &&
                shot.stack.connect(both, out) && shot.stack.connect(solve, follows, EffectPorts::Motion),
            "a Camera 3D follows the same track");
    check(apart(shot.place(5).value(), still) < 1e-6, "with that camera the world holds still: the text is not moved twice");
    shot.set(text, SceneValues::TextFloats + TrackLinkValues::Mode, static_cast<float>(TrackLinkValues::Stabilize));
    check(apart(shot.place(5).value(), path(5) * path(0).inverse() * still) < 1e-3,
          "Stabilize before that camera: the text stays on the screen");

    // Project file.
    const QJsonArray saved = graph.stack.toJson();
    const EffectStack back = EffectStack::fromJson(QJsonDocument::fromJson(QJsonDocument(saved).toJson()).array());
    check(back == graph.stack, "graph, track and link values survive the project file");
}

// --- masks -------------------------------------------------------------------

void testMasks() {
    // A clip: a red square before a green screen.
    QImage picture(160, 90, QImage::Format_RGBA8888);
    picture.fill(QColor(20, 200, 40));
    for (int y = 30; y < 60; ++y) {
        for (int x = 60; x < 100; ++x) {
            picture.setPixelColor(x, y, QColor(200, 40, 30));
        }
    }
    const auto footage = [&](const QString& path) -> std::optional<AnalysisFootage> {
        if (!path.isEmpty()) {
            return std::nullopt;
        }
        return AnalysisFootage::of(QStringLiteral("clip.png"), picture, {}, FrameRate(24, 1), FrameRateConversion::Nearest,
                                   ColorTransformRequest{});
    };
    Graph graph;
    const int key = graph.add("key.ibk");
    const int tracker = graph.add("scene3d.objectTracker");
    require(graph.stack.connect(EffectStack::MediaIn, key), "the key reads the clip");
    check(!FootageMask::of(graph.stack, tracker, footage), "no mask: none is computed");
    require(graph.stack.connect(key, tracker, EffectPorts::Mask), "the key is the object mask");
    const std::shared_ptr<FootageMask> mask = FootageMask::of(graph.stack, tracker, footage);
    require(mask != nullptr, "a mask");
    const std::vector<float> weights = mask->weights(0, 160, 90);
    check(weights.size() == 160U * 90U && weights[45U * 160U + 80U] > 0.9F && weights[10U * 160U + 20U] < 0.1F,
          QStringLiteral("a key of the clip is the mask (%1 inside, %2 outside)")
              .arg(weights[45U * 160U + 80U]).arg(weights[10U * 160U + 20U]));
    check(mask->key(0) == mask->key(0), "its key is steady");
    std::string error;
    try {
        FootageMask::of(graph.stack, tracker, {})->weights(0, 160, 90);
    } catch (const std::exception& failure) {
        error = failure.what();
    }
    check(!error.empty(), "footage that is missing is an error, never an empty mask");
}

} // namespace

int main(int argc, char** argv) {
    QGuiApplication app(argc, argv);
    testHomography();
    testSolver();
    testAlignment();
    testPictures();
    testOlderValues();
    testGraph();
    testCameras();
    testMasks();
    return fxtest::finish("object_tracking_tests");
}
