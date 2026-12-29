// Camera Tracker (3D): geometry, data package, solver (dolly, focal and
// distortion solve, outliers, nodal pans, segments), world alignment, the
// feature tracker on rendered pictures (cache, cancel + resume, cuts, dark
// frames, mask exclusion), the graph (typed ports, Track input modes, gaps,
// unchanged hash without a tracker, Camera Manager) and Bake to Keyframes
// with undo. Synthetic scenes with known cameras; no GPU, no files.

#include "Support/TestCheck.h"
#include "App/Tracking/CameraTrackOverlay.h"
#include "App/Tracking/CameraTrackResults.h"
#include "App/Tracking/TrackerResults.h"
#include "backend/Effects/Stack/NodeView.h"
#include "backend/Effects/Stack/TrackSource.h"
#include "backend/Effects/Catalog/EffectCatalog.h"
#include "backend/Effects/Stack/EffectStack.h"
#include "backend/Scene3D/Graph/SceneParameters.h"
#include "backend/Scene3D/Graph/SceneRecipe.h"
#include "backend/Scene3D/Model/Camera3D.h"
#include "backend/Tracking/Camera/CameraAlignment.h"
#include "backend/Tracking/Camera/CameraGeometry.h"
#include "backend/Tracking/Camera/CameraSolver.h"
#include "backend/Tracking/Camera/CameraTrackAnalyzer.h"
#include "backend/Tracking/Camera/CameraTrackBinding.h"
#include "backend/Tracking/Camera/CameraTrackData.h"
#include "backend/Tracking/Camera/CameraTrackerParameters.h"
#include "backend/Tracking/Camera/EpipolarGeometry.h"
#include "backend/Tracking/Camera/FeatureTracker.h"
#include "backend/Tracking/Model/TrackerParameters.h"

#include <QGuiApplication>
#include <QImage>
#include <QPainter>
#include <QJsonDocument>
#include <QFile>
#include <QJsonArray>
#include <QJsonObject>
#include <QTemporaryDir>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <functional>
#include <thread>

using fxtest::check;
using fxtest::require;
using namespace CameraGeometry;

namespace {

constexpr double Pi = 3.14159265358979323846;

// --- deterministic noise -----------------------------------------------------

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

// --- synthetic cameras ---------------------------------------------------------

// A camera in the Camera 3D convention (camera -> world, looking along -Z):
// yaw about +Y, then pitch about the camera's X.
CameraTrackFrame cameraAt(std::int64_t frame, const V3& position, double yawDegrees, double pitchDegrees) {
    CameraTrackFrame result;
    result.frame = frame;
    const M3 rotation = CameraGeometry::eulerRotation({pitchDegrees, yawDegrees, 0.0}, 2 /* YXZ: pitch, then yaw */);
    result.rotation = rotation.m;
    result.position = {position.x, position.y, position.z};
    return result;
}

struct Truth {
    std::vector<CameraTrackFrame> cameras;
    std::vector<V3> points;
    CameraLens lens;
    int width = 640;
    int height = 360;
};

// A ground plane (Y = 0), a wall (Z = -14) and two boxes.
std::vector<V3> scenePoints(Noise& noise) {
    std::vector<V3> points;
    for (int i = 0; i < 420; ++i) {
        points.push_back({-7.0 + 14.0 * noise.uniform(), 0.0, -2.0 - 12.0 * noise.uniform()});
    }
    for (int i = 0; i < 160; ++i) {
        points.push_back({-7.0 + 14.0 * noise.uniform(), 5.0 * noise.uniform(), -14.0});
    }
    for (int i = 0; i < 120; ++i) {
        const double side = noise.uniform() < 0.5 ? -1.0 : 1.0;
        points.push_back({side * 2.0 + noise.uniform(), noise.uniform(), -7.0 - noise.uniform()});
    }
    return points;
}

// Projects the scene into feature frames; `noise` px of Gaussian noise;
// `outliers`: share of observations moved by 15..40 px.
FeatureTrackCache project(const Truth& truth, double pixelNoise, double outliers = 0.0, std::uint64_t seed = 7) {
    Noise noise(seed);
    FeatureTrackCache cache;
    cache.width = truth.width;
    cache.height = truth.height;
    CameraLens lens = truth.lens;
    const Intrinsics k = intrinsicsOf(lens, truth.width, truth.height);
    for (const CameraTrackFrame& camera : truth.cameras) {
        FeatureFrame frame;
        frame.frame = camera.frame;
        frame.segment = 0;
        frame.key = 1000 + static_cast<std::uint64_t>(camera.frame);
        if (&camera == &truth.cameras.front()) {
            frame.flags = CameraTrackFlags::SegmentStart;
        }
        const Pose pose = fromTrackFrame(camera);
        for (std::size_t i = 0; i < truth.points.size(); ++i) {
            double u = 0.0;
            double v = 0.0;
            if (!k.project(pose.toCamera(truth.points[i]), &u, &v) || u < 4 || v < 4 || u > truth.width - 5 ||
                v > truth.height - 5) {
                continue;
            }
            u += pixelNoise * noise.gaussian();
            v += pixelNoise * noise.gaussian();
            if (outliers > 0.0 && noise.uniform() < outliers) {
                const double angle = 2.0 * Pi * noise.uniform();
                const double distance = 15.0 + 25.0 * noise.uniform();
                u += distance * std::cos(angle);
                v += distance * std::sin(angle);
            }
            frame.points.push_back({static_cast<std::int32_t>(i), static_cast<float>(u), static_cast<float>(v)});
        }
        cache.frames.push_back(std::move(frame));
    }
    cache.nextId = static_cast<std::int32_t>(truth.points.size());
    return cache;
}

Truth dollyTruth(int frames = 48) {
    Truth truth;
    Noise noise(11);
    truth.points = scenePoints(noise);
    truth.lens.focalMm = 35.0;
    for (int f = 0; f < frames; ++f) {
        const double t = static_cast<double>(f) / (frames - 1);
        truth.cameras.push_back(cameraAt(f, {-1.0 + 2.0 * t, 1.7, 0.6 - 1.2 * t}, 12.0 * t, -9.0));
    }
    return truth;
}

CameraSolveSettings solveSettings(const Truth& truth) {
    CameraSolveSettings settings;
    settings.focalMm = truth.lens.focalMm;
    settings.filmbackWidthMm = truth.lens.filmbackWidthMm;
    settings.filmbackHeightMm = truth.lens.filmbackHeightMm;
    settings.outlierThreshold = 2.0;
    return settings;
}

double angleBetween(const CameraTrackFrame& a, const CameraTrackFrame& b) {
    const M3 d = rotationOf(a).transposed() * rotationOf(b);
    const double c = std::clamp((d(0, 0) + d(1, 1) + d(2, 2) - 1.0) / 2.0, -1.0, 1.0);
    return std::acos(c) * 180.0 / Pi;
}

// Largest position / rotation error after the default alignment (Ground
// Auto, camera height = the truth's, origin below the first camera, X
// along its right): the truth shifted so its first camera's foot point is
// the origin.
void trajectoryError(const CameraTrackData& solved, const Truth& truth, double* position, double* rotation,
                     int* solvedFrames) {
    const V3 origin{truth.cameras.front().position[0], 0.0, truth.cameras.front().position[2]};
    *position = 0.0;
    *rotation = 0.0;
    *solvedFrames = 0;
    for (const CameraTrackFrame& expected : truth.cameras) {
        const CameraTrackFrame* frame = solved.solvedAt(expected.frame);
        if (!frame) {
            continue;
        }
        ++*solvedFrames;
        const V3 want = positionOf(expected) - origin;
        *position = std::max(*position, norm(positionOf(*frame) - want));
        *rotation = std::max(*rotation, angleBetween(*frame, expected));
    }
}

CameraAlignSettings alignFor(const Truth& truth) {
    CameraAlignSettings align;
    align.ground = CameraGroundMode::Auto;
    align.cameraHeight = truth.cameras.front().position[1];
    return align;
}

// --- geometry ------------------------------------------------------------------

void testGeometry() {
    Noise noise(3);
    double worst = 0.0;
    for (int order = 0; order < 6; ++order) {
        for (int i = 0; i < 50; ++i) {
            const V3 angles{-170.0 + 340.0 * noise.uniform(), -80.0 + 160.0 * noise.uniform(),
                            -170.0 + 340.0 * noise.uniform()};
            const M3 r = CameraGeometry::eulerRotation(angles, order);
            const M3 back = CameraGeometry::eulerRotation(eulerDegrees(r, order), order);
            for (int k = 0; k < 9; ++k) {
                worst = std::max(worst, std::abs(r.m[static_cast<std::size_t>(k)] - back.m[static_cast<std::size_t>(k)]));
            }
        }
    }
    check(worst < 1e-9, QStringLiteral("Euler decomposition round-trips in every rotation order (%1)").arg(worst));
    // Continuity: a yaw passing 180 degrees stays continuous near the previous angles.
    const V3 previous{0.0, 179.0, 0.0};
    const V3 next = eulerDegrees(CameraGeometry::eulerRotation({0.0, 181.0, 0.0}, 0), 0, &previous);
    check(std::abs(next.y - 181.0) < 1e-6 && std::abs(next.x) < 1e-6,
          QStringLiteral("continuous Euler angles across 180 degrees (%1)").arg(next.y));
    // The matching Scene3D convention: the Camera 3D world matrix rotation.
    {
        const CameraTrackFrame frame = cameraAt(0, {1, 2, 3}, 30.0, -10.0);
        const Pose pose = fromTrackFrame(frame);
        CameraTrackFrame back;
        toTrackFrame(pose, &back);
        double error = 0.0;
        for (int k = 0; k < 9; ++k) {
            error = std::max(error, std::abs(back.rotation[static_cast<std::size_t>(k)] -
                                             frame.rotation[static_cast<std::size_t>(k)]));
        }
        error = std::max(error, norm(positionOf(back) - positionOf(frame)));
        // The camera looks along its -Z: a point in front lands at +z (CV).
        const V3 ahead = positionOf(frame) - rotationOf(frame).column(2) * 5.0;
        check(error < 1e-12 && std::abs(pose.toCamera(ahead).z - 5.0) < 1e-9,
              "solver pose <-> Camera 3D frame round trip, camera looks along -Z");
    }
    // Lens: undistort inverts distort.
    {
        Intrinsics k;
        k.k1 = -0.12;
        k.k2 = 0.03;
        k.p1 = 0.002;
        k.p2 = -0.001;
        double worstLens = 0.0;
        for (double x = -0.6; x <= 0.6; x += 0.1) {
            for (double y = -0.4; y <= 0.4; y += 0.1) {
                double xd = 0.0;
                double yd = 0.0;
                double ux = 0.0;
                double uy = 0.0;
                k.distort(x, y, &xd, &yd);
                k.undistort(xd, yd, &ux, &uy);
                worstLens = std::max(worstLens, std::hypot(ux - x, uy - y));
            }
        }
        check(worstLens < 1e-8, QStringLiteral("Brown-Conrady undistort inverts distort (%1)").arg(worstLens));
    }
    // Two views: the essential matrix gives back the relative pose.
    {
        Truth truth = dollyTruth(2);
        Pose a = fromTrackFrame(truth.cameras[0]);
        Pose b = fromTrackFrame(truth.cameras[1]);
        const Pose relative{b.rotation * a.rotation.transposed(), b.translation - b.rotation * a.rotation.transposed() * a.translation};
        std::vector<EpipolarGeometry::Match> matches;
        for (const V3& point : truth.points) {
            const V3 pa = a.toCamera(point);
            const V3 pb = b.toCamera(point);
            if (pa.z > 0.1 && pb.z > 0.1) {
                matches.push_back({pa.x / pa.z, pa.y / pa.z, pb.x / pb.z, pb.y / pb.z});
            }
        }
        const EpipolarGeometry::EpipolarFit fit = EpipolarGeometry::fitEpipolar(matches, 1e-4, true);
        Pose solved;
        std::vector<V3> points;
        std::vector<char> valid;
        require(fit.ok && EpipolarGeometry::decomposeEssential(fit.matrix, matches, fit.inliers, &solved, &points, &valid),
                "essential matrix of a synthetic pair");
        const double rotationError = norm(V3{solved.rotation(0, 1) - relative.rotation(0, 1),
                                             solved.rotation(0, 2) - relative.rotation(0, 2),
                                             solved.rotation(1, 2) - relative.rotation(1, 2)});
        const double directionError = norm(normalized(solved.translation) - normalized(relative.translation));
        check(rotationError < 1e-6 && directionError < 1e-6,
              QStringLiteral("relative pose from the essential matrix (%1, %2)").arg(rotationError).arg(directionError));
    }
}

void testDataPackage() {
    CameraTrackAnalysis analysis;
    analysis.source = QStringLiteral("clip.mov");
    analysis.features.width = 640;
    analysis.features.height = 360;
    analysis.features.nextId = 3;
    analysis.features.frames.push_back({10, 0xABCDEF1234ULL, CameraTrackFlags::SegmentStart, 0, {{0, 1.5F, 2.25F}, {2, 3.0F, 4.125F}}});
    analysis.features.frames.push_back({11, 0x42ULL, CameraTrackFlags::Dark, -1, {}});
    CameraTrackData& data = analysis.solve;
    data.rate = FrameRate(24000, 1001);
    data.width = 640;
    data.height = 360;
    data.lens.focalMm = 28.5;
    data.lens.k1 = -0.05;
    data.error = 0.4;
    CameraTrackFrame frame = cameraAt(10, {1, 2, 3}, 20.0, -5.0);
    frame.flags = CameraTrackFlags::Solved | CameraTrackFlags::SegmentStart;
    frame.focalMm = 28.5;
    frame.confidence = 0.75F;
    frame.error = 0.375F;
    frame.tracks = 140;
    data.frames.push_back(frame);
    CameraTrackFrame gap;
    gap.frame = 11;
    gap.flags = CameraTrackFlags::Dark;
    gap.segment = -1;
    data.frames.push_back(gap);
    data.points.push_back({0, 0, {0.5, 0.0, -4.0}, 0.25F, 12});
    data.points.push_back({2, 0, {-1.5, 1.0, -6.0}, 0.5F, 9});
    data.segments.push_back({10, 10, true, 0.4, 1, 2, false});
    analysis.raw = data;
    analysis.solveKey = 0x1234567890ABCDEFULL;
    analysis.alignKey = 0xFEDCBA0987654321ULL;
    const QByteArray json = QJsonDocument(analysis.toJson()).toJson(QJsonDocument::Compact);
    const CameraTrackAnalysis back = CameraTrackAnalysis::fromJson(QJsonDocument::fromJson(json).object());
    check(back == analysis, "CameraTrackAnalysis survives JSON (features, raw, aligned solve, keys)");
    check(back.solve.solvedAt(10) && !back.solve.solvedAt(11) && !back.solve.solvedAt(12) && back.solve.point(2) &&
              !back.solve.point(1),
          "per-frame status: a solved frame, a dark gap, outside the range; points by id");
}

// --- solver ----------------------------------------------------------------------

void testSolveDolly() {
    const Truth truth = dollyTruth();
    const FeatureTrackCache features = project(truth, 0.25);
    const auto started = std::chrono::steady_clock::now();
    const CameraTrackData raw = solveCameraTrack(features, solveSettings(truth), FrameRate(24, 1));
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
    const CameraTrackData solved = alignCameraTrack(raw, alignFor(truth));
    double position = 0.0;
    double rotation = 0.0;
    int count = 0;
    trajectoryError(solved, truth, &position, &rotation, &count);
    std::printf("dolly: %d/%zu frames, %.3f px, position %.4f m, rotation %.3f deg, %d keyframes, %.2f s\n", count,
                truth.cameras.size(), solved.error, position, rotation,
                solved.segments.empty() ? 0 : solved.segments[0].keyframes, seconds);
    check(count == static_cast<int>(truth.cameras.size()), "every frame of a dolly shot is solved");
    check(solved.error < 0.45, QStringLiteral("reprojection error near the noise (%1 px)").arg(solved.error));
    check(position < 0.03 && rotation < 0.25,
          QStringLiteral("camera path in the aligned world (%1 m, %2 deg)").arg(position).arg(rotation));
    check(solved.segments.size() == 1 && solved.segments[0].solved && !solved.segments[0].nodal,
          "one solved segment with parallax");
    // Per frame and per point statistics.
    bool frameStats = true;
    for (const CameraTrackFrame& frame : solved.frames) {
        frameStats = frameStats && frame.solved() && frame.error > 0.0F && frame.error < 1.0F && frame.tracks > 50 &&
                     frame.confidence > 0.5F;
    }
    check(frameStats, "per-frame error, track count and confidence");
    const auto badPoints = std::count_if(solved.points.begin(), solved.points.end(),
                                         [](const CameraTrackPoint& point) { return point.error > 1.0F; });
    check(!solved.points.empty() && badPoints == 0, "per-track reprojection error below 1 px");
    // Ground points of the truth land on Y = 0 (aligned).
    double ground = 0.0;
    int groundCount = 0;
    for (const CameraTrackPoint& point : solved.points) {
        if (point.id < 420) {
            ground += std::abs(point.position[1]);
            ++groundCount;
        }
    }
    check(groundCount > 50 && ground / groundCount < 0.01,
          QStringLiteral("auto ground: the floor at Y = 0 (%1 m)").arg(ground / std::max(1, groundCount)));
    check(seconds < 20.0, QStringLiteral("solve time %1 s").arg(seconds));
}

void testSolveIntrinsics() {
    Truth truth = dollyTruth(60);
    // Focal length: start at 28 mm, truth 35 mm.
    {
        const FeatureTrackCache features = project(truth, 0.2);
        CameraSolveSettings settings = solveSettings(truth);
        settings.focalMm = 28.0;
        settings.solveFocal = true;
        const CameraTrackData solved = solveCameraTrack(features, settings, FrameRate(24, 1));
        std::printf("focal solve: %.3f mm (truth 35), %.3f px\n", solved.lens.focalMm, solved.error);
        check(std::abs(solved.lens.focalMm - 35.0) < 0.7 && solved.error < 0.5,
              QStringLiteral("focal length solved from a 28 mm start (%1 mm)").arg(solved.lens.focalMm));
        CameraSolveSettings fixed = settings; // wrong and fixed: a worse fit
        fixed.solveFocal = false;
        const CameraTrackData wrong = solveCameraTrack(features, fixed, FrameRate(24, 1));
        check(wrong.error > solved.error, "a wrong fixed focal length fits worse than the solved one");
    }
    // Radial distortion k1 = -0.08.
    {
        truth.lens.k1 = -0.08;
        const FeatureTrackCache features = project(truth, 0.2);
        CameraSolveSettings settings = solveSettings(truth);
        settings.k1 = 0.0;
        settings.distortion = CameraDistortionMode::SolveK1;
        const CameraTrackData solved = solveCameraTrack(features, settings, FrameRate(24, 1));
        settings.distortion = CameraDistortionMode::Off;
        const CameraTrackData ignored = solveCameraTrack(features, settings, FrameRate(24, 1));
        std::printf("distortion solve: k1 %.4f (truth -0.08), %.3f px; ignored %.3f px\n", solved.lens.k1, solved.error,
                    ignored.error);
        check(std::abs(solved.lens.k1 + 0.08) < 0.01 && solved.error < 0.5,
              QStringLiteral("radial distortion k1 solved (%1)").arg(solved.lens.k1));
        check(ignored.error > solved.error, "ignoring the distortion fits worse");
        // Fixed (known) distortion reproduces the same fit.
        settings.distortion = CameraDistortionMode::Fixed;
        settings.k1 = -0.08;
        const CameraTrackData fixed = solveCameraTrack(features, settings, FrameRate(24, 1));
        check(fixed.error < 0.5 && fixed.lens.k1 == -0.08, "fixed distortion values are used as given");
    }
}

void testSolveOutliers() {
    const Truth truth = dollyTruth();
    const FeatureTrackCache features = project(truth, 0.25, 0.03, 21);
    const CameraTrackData solved = alignCameraTrack(solveCameraTrack(features, solveSettings(truth), FrameRate(24, 1)),
                                                    alignFor(truth));
    double position = 0.0;
    double rotation = 0.0;
    int count = 0;
    trajectoryError(solved, truth, &position, &rotation, &count);
    std::printf("outliers 3%%: %.3f px, position %.4f m, rotation %.3f deg\n", solved.error, position, rotation);
    check(count == static_cast<int>(truth.cameras.size()) && position < 0.05 && rotation < 0.4 && solved.error < 0.6,
          QStringLiteral("3 %% gross outliers are removed (%1 m, %2 deg, %3 px)").arg(position).arg(rotation).arg(solved.error));
}

void testSolveNodal() {
    Truth truth;
    Noise noise(5);
    for (int i = 0; i < 500; ++i) {
        // Far away all around the front.
        const double yaw = (-60.0 + 120.0 * noise.uniform()) * Pi / 180.0;
        const double pitch = (-25.0 + 50.0 * noise.uniform()) * Pi / 180.0;
        const double distance = 40.0 + 40.0 * noise.uniform();
        truth.points.push_back({-std::sin(yaw) * std::cos(pitch) * distance, 1.6 + std::sin(pitch) * distance,
                                -std::cos(yaw) * std::cos(pitch) * distance});
    }
    for (int f = 0; f < 40; ++f) {
        truth.cameras.push_back(cameraAt(f, {0.0, 1.6, 0.0}, 30.0 * f / 39.0, 3.0 * std::sin(f * 0.2)));
    }
    const FeatureTrackCache features = project(truth, 0.2);
    const CameraTrackData solved = alignCameraTrack(solveCameraTrack(features, solveSettings(truth), FrameRate(24, 1)),
                                                    alignFor(truth));
    double rotation = 0.0;
    double movement = 0.0;
    int count = 0;
    for (const CameraTrackFrame& expected : truth.cameras) {
        if (const CameraTrackFrame* frame = solved.solvedAt(expected.frame)) {
            ++count;
            rotation = std::max(rotation, angleBetween(*frame, expected));
            movement = std::max(movement, norm(positionOf(*frame) - positionOf(solved.frames.front())));
        }
    }
    std::printf("nodal pan: %d frames, rotation %.3f deg, %.3f px\n", count, rotation, solved.error);
    check(solved.segments.size() == 1 && solved.segments[0].nodal, "a pan without parallax is solved as nodal");
    check(count == 40 && rotation < 0.2 && movement < 1e-9 && std::abs(solved.frames.front().position[1] - 1.6) < 1e-9,
          QStringLiteral("nodal: rotations only, the camera stays at its height (%1 deg)").arg(rotation));
    check(solved.segments[0].focal == CameraFocalOrigin::Fixed && !CameraTrackResults::lensNotes(solved).isEmpty() &&
              CameraTrackResults::lensNotes(solved).front().contains(QLatin1String("Focal = Fixed")),
          "nodal with Focal = Fixed: marked as fixed in the status");

    // Focal = Solve on a 30 degree pan, started 15 % off: the rotation alone
    // measures the focal length.
    CameraSolveSettings solveFocal = solveSettings(truth);
    solveFocal.solveFocal = true;
    solveFocal.focalMm = truth.lens.focalMm * 0.85;
    const CameraTrackData focal = solveCameraTrack(features, solveFocal, FrameRate(24, 1));
    std::printf("nodal focal: %.3f mm (truth %.1f, start %.2f), pan %.1f deg\n", focal.lens.focalMm,
                truth.lens.focalMm, solveFocal.focalMm, focal.segments.empty() ? 0.0 : focal.segments[0].rotationDegrees);
    check(focal.segments.size() == 1 && focal.segments[0].nodal &&
              focal.segments[0].focal == CameraFocalOrigin::Solved &&
              std::abs(focal.lens.focalMm - truth.lens.focalMm) < 0.02 * truth.lens.focalMm &&
              std::abs(focal.segments[0].focalMm - focal.lens.focalMm) < 1e-9,
          QStringLiteral("nodal pan of 30 deg: focal length solved from the rotation (%1 mm)").arg(focal.lens.focalMm));
    check(CameraTrackResults::lensNotes(focal).size() == 1 &&
              CameraTrackResults::lensNotes(focal).front().contains(QLatin1String("solved from the rotation")),
          "the status names the solved nodal focal length");

    // A small pan cannot measure it: the start value stays, and says so.
    Truth small = truth;
    small.cameras.clear();
    for (int f = 0; f < 40; ++f) {
        small.cameras.push_back(cameraAt(f, {0.0, 1.6, 0.0}, 6.0 * f / 39.0, 0.5 * std::sin(f * 0.2)));
    }
    const CameraTrackData fixed = solveCameraTrack(project(small, 0.2), solveFocal, FrameRate(24, 1));
    check(fixed.segments.size() == 1 && fixed.segments[0].nodal &&
              fixed.segments[0].focal == CameraFocalOrigin::StartValue &&
              std::abs(fixed.lens.focalMm - solveFocal.focalMm) < 1e-6 && fixed.segments[0].rotationDegrees < 12.0,
          QStringLiteral("a 6 deg pan keeps the start focal length (%1 mm)").arg(fixed.lens.focalMm));
    check(CameraTrackResults::lensNotes(fixed).size() == 1 &&
              CameraTrackResults::lensNotes(fixed).front().contains(QLatin1String("could not be solved")),
          "the status says the nodal focal length could not be solved");
    // The focal origin survives the package JSON.
    CameraTrackAnalysis package;
    package.solve = fixed;
    const CameraTrackAnalysis back = CameraTrackAnalysis::fromJson(package.toJson());
    check(back.solve.segments == fixed.segments, "segment focal origin and pan survive JSON");
}

void testSolveSegments() {
    Truth truth = dollyTruth(60);
    FeatureTrackCache features = project(truth, 0.25);
    // Frames 25..29: dark, no points. From frame 30 on: a new segment with new ids.
    for (FeatureFrame& frame : features.frames) {
        if (frame.frame >= 25 && frame.frame <= 29) {
            frame.points.clear();
            frame.flags = CameraTrackFlags::Dark;
            frame.segment = -1;
        } else if (frame.frame >= 30) {
            frame.segment = 1;
            for (FeatureObservation& point : frame.points) {
                point.id += 10000;
            }
            if (frame.frame == 30) {
                frame.flags = CameraTrackFlags::SegmentStart;
            }
        }
    }
    const CameraTrackData solved = alignCameraTrack(solveCameraTrack(features, solveSettings(truth), FrameRate(24, 1)),
                                                    alignFor(truth));
    bool gaps = true;
    for (std::int64_t f = 25; f <= 29; ++f) {
        gaps = gaps && solved.at(f) && !solved.solvedAt(f) && (solved.at(f)->flags & CameraTrackFlags::Dark);
    }
    check(gaps, "dark frames are gaps (no camera), flagged Dark");
    check(solved.segments.size() == 2 && solved.segments[0].solved && solved.segments[1].solved &&
              solved.segments[0].last == 24 && solved.segments[1].first == 30,
          "a dropout splits the shot into two separately solved segments");
    bool pointsApart = true;
    for (const CameraTrackPoint& point : solved.points) {
        pointsApart = pointsApart && (point.id >= 10000 ? point.segment == 1 : point.segment == 0);
    }
    check(pointsApart, "segments never share points");
    // Each segment is aligned on its own: both start at the origin below their first camera.
    const CameraTrackFrame* second = solved.solvedAt(30);
    check(second && std::abs(second->position[0]) < 1e-6 && std::abs(second->position[2]) < 1e-6 &&
              std::abs(second->position[1] - 1.7) < 0.05,
          "the second segment is aligned to its own first camera");
}

void testAlignment() {
    const Truth truth = dollyTruth();
    const CameraTrackData raw = solveCameraTrack(project(truth, 0.1), solveSettings(truth), FrameRate(24, 1));
    // Origin at ground point 0, X towards ground point 1, 2 m between 0 and 1... the
    // scale points give the real distance.
    const auto groundPoint = [&](int id) { return truth.points[static_cast<std::size_t>(id)]; };
    int a = -1;
    int b = -1;
    for (int id = 0; id < 420 && b < 0; ++id) {
        if (raw.point(id)) {
            (a < 0 ? a : b) = id;
        }
    }
    require(a >= 0 && b >= 0, "two solved ground points");
    CameraAlignSettings settings;
    settings.ground = CameraGroundMode::Auto;
    settings.origin = a;
    settings.axis = b;
    settings.scaleA = a;
    settings.scaleB = b;
    settings.scaleDistance = norm(groundPoint(a) - groundPoint(b));
    QStringList notes;
    const CameraTrackData aligned = alignCameraTrack(raw, settings, &notes);
    const CameraTrackPoint* origin = aligned.point(a);
    const CameraTrackPoint* axis = aligned.point(b);
    require(origin && axis, "aligned points exist");
    check(norm(V3{origin->position[0], origin->position[1], origin->position[2]}) < 0.02 &&
              std::abs(axis->position[1]) < 0.02 && std::abs(axis->position[2]) < 0.02 &&
              std::abs(axis->position[0] - settings.scaleDistance) < 0.02,
          "origin point at 0, axis point on +X at the scale distance");
    // Distances anywhere follow the scale.
    const double expected = norm(positionOf(truth.cameras.front()) - positionOf(truth.cameras.back()));
    const double measured = norm(positionOf(aligned.frames.front()) - positionOf(aligned.frames.back()));
    check(std::abs(measured - expected) < 0.03, QStringLiteral("metric scale from two points (%1 vs %2 m)").arg(measured).arg(expected));
    // A point of no segment: a note, the default is used.
    settings.origin = 999999;
    notes.clear();
    alignCameraTrack(raw, settings, &notes);
    check(!notes.isEmpty(), "a marked point that does not exist gives a note");
}

// --- pictures --------------------------------------------------------------------

float hashUnit(int x, int y, std::uint32_t seed) {
    std::uint32_t h = static_cast<std::uint32_t>(x) * 374761393U + static_cast<std::uint32_t>(y) * 668265263U +
                      seed * 2246822519U;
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

float surface(double u, double v, std::uint32_t seed) {
    return 0.12F + 0.45F * valueNoise(u, v, 0.45, seed) + 0.28F * valueNoise(u, v, 0.2, seed + 1) +
           0.12F * valueNoise(u, v, 0.1, seed + 2);
}

// Ray-cast pictures of a textured floor (Y = 0) and wall (Z = -12), 2 x 2
// supersampled, with an optional cut (other textures), dark frames and a
// square that moves on its own in screen space (a "person" to mask out).
struct PictureScene {
    Truth truth;
    std::int64_t cutAt = -1;
    std::int64_t darkFirst = -1;
    std::int64_t darkLast = -2;
    bool mover = false;

    float shade(std::int64_t frame, const Pose& pose, double u, double v) const {
        const Intrinsics k = intrinsicsOf(truth.lens, truth.width, truth.height);
        const std::uint32_t seed = cutAt >= 0 && frame >= cutAt ? 900 : 100;
        const V3 ray = pose.rotation.transposed() * V3{(u - k.cx) / k.fx, (v - k.cy) / k.fy, 1.0};
        const V3 origin = pose.centre();
        double best = 1e30;
        float value = 0.5F;
        if (ray.y < -1e-9) {
            const double t = -origin.y / ray.y;
            const V3 hit = origin + ray * t;
            if (t > 0 && t < best && hit.z > -12.0) {
                best = t;
                value = surface(hit.x, hit.z, seed);
            }
        }
        if (ray.z < -1e-9) {
            const double t = (-12.0 - origin.z) / ray.z;
            const V3 hit = origin + ray * t;
            if (t > 0 && t < best && hit.y >= 0.0) {
                best = t;
                value = surface(hit.x + 50.0, hit.y, seed + 7);
            }
        }
        return value;
    }

    LumaImage render(std::int64_t frame) const {
        const CameraTrackFrame& camera = truth.cameras[static_cast<std::size_t>(frame)];
        const Pose pose = fromTrackFrame(camera);
        LumaImage image(truth.width, truth.height);
        for (int y = 0; y < truth.height; ++y) {
            for (int x = 0; x < truth.width; ++x) {
                float sum = 0.0F;
                for (int s = 0; s < 4; ++s) {
                    sum += shade(frame, pose, x - 0.25 + 0.5 * (s & 1), y - 0.25 + 0.5 * (s >> 1));
                }
                float value = 0.25F * sum;
                if (mover) {
                    const double cx = 60.0 + 4.0 * static_cast<double>(frame);
                    const double cy = 120.0 - 1.5 * static_cast<double>(frame);
                    if (std::abs(x - cx) < 28.0 && std::abs(y - cy) < 28.0) {
                        value = surface((x - cx) * 0.02, (y - cy) * 0.02, 4242);
                    }
                }
                if (frame >= darkFirst && frame <= darkLast) {
                    value *= 0.02F;
                }
                image.at(x, y) = value;
            }
        }
        return image;
    }
};

class PictureSource final : public TrackFrameSource {
public:
    explicit PictureSource(const PictureScene& scene) : scene_(scene) {}
    std::optional<LumaImage> luma(std::int64_t frame) override {
        ++reads;
        return scene_.render(frame);
    }
    std::int64_t sourceFrameOf(std::int64_t frame) const override { return frame; }
    std::uint64_t identity() const override { return 0xCA3E5A; }
    int reads = 0;

private:
    const PictureScene& scene_;
};

PictureScene pictureScene(int frames) {
    PictureScene scene;
    scene.truth.width = 320;
    scene.truth.height = 180;
    scene.truth.lens.focalMm = 24.0;
    for (int f = 0; f < frames; ++f) {
        const double t = static_cast<double>(f) / (frames - 1);
        scene.truth.cameras.push_back(cameraAt(f, {-0.6 + 1.2 * t, 1.6, 1.0 - 1.4 * t}, 8.0 * t, -14.0));
    }
    return scene;
}

CameraTrackJob pictureJob(const PictureScene& scene) {
    CameraTrackJob job;
    job.features.firstFrame = 0;
    job.features.lastFrame = static_cast<std::int64_t>(scene.truth.cameras.size()) - 1;
    job.features.settings.analysisHeight = 0;
    job.features.settings.featureCount = 300;
    job.features.settings.minimumDistance = 10;
    job.solve = solveSettings(scene.truth);
    job.align.ground = CameraGroundMode::Auto;
    job.align.cameraHeight = 1.6;
    job.rate = FrameRate(24, 1);
    return job;
}

void testPictureTracking() {
    PictureScene scene = pictureScene(36);
    PictureSource source(scene);
    CameraTrackJob job = pictureJob(scene);
    const auto started = std::chrono::steady_clock::now();
    const CameraTrackRunResult first = runCameraTrackAnalysis(job, source, nullptr, {});
    const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - started).count();
    double position = 0.0;
    double rotation = 0.0;
    int count = 0;
    trajectoryError(first.analysis.solve, scene.truth, &position, &rotation, &count);
    std::printf("pictures: %d/%zu solved, %.3f px, position %.3f m, rotation %.3f deg, %zu points, %.2f s\n", count,
                scene.truth.cameras.size(), first.analysis.solve.error, position, rotation,
                first.analysis.solve.points.size(), seconds);
    check(first.computed == 36 && first.reused == 0 && first.solved, "a first run tracks every frame and solves");
    check(first.analysis.features.frames.size() == 36 && first.analysis.features.frames.front().points.size() > 100,
          "features are detected on the static structure");
    check(count == 36 && first.analysis.solve.error < 0.8,
          QStringLiteral("rendered dolly: every frame solved (%1 px)").arg(first.analysis.solve.error));
    check(position < 0.08 && rotation < 0.8,
          QStringLiteral("rendered dolly: camera path (%1 m, %2 deg)").arg(position).arg(rotation));

    // The cache: an unchanged run reads no frame, tracks nothing, solves nothing.
    job.previous = first.analysis;
    job.features.previous = first.analysis.features;
    source.reads = 0;
    const CameraTrackRunResult again = runCameraTrackAnalysis(job, source, nullptr, {});
    check(again.computed == 0 && again.reused == 36 && !again.solved && source.reads == 0 &&
              again.analysis == first.analysis,
          "an unchanged run is fully cached (no decode, no solve, same result)");
    // Alignment only: realigned, neither tracked nor solved.
    CameraTrackJob aligned = job;
    aligned.align.cameraHeight = 3.2;
    const CameraTrackRunResult realigned = runCameraTrackAnalysis(aligned, source, nullptr, {});
    const double heightRatio =
        realigned.analysis.solve.frames.front().position[1] / first.analysis.solve.frames.front().position[1];
    check(realigned.computed == 0 && !realigned.solved && std::abs(heightRatio - 2.0) < 1e-6,
          "a changed alignment re-aligns only");
    // Lens settings: re-solved, not re-tracked.
    CameraTrackJob lens = job;
    lens.solve.outlierThreshold = 1.5;
    const CameraTrackRunResult resolved = runCameraTrackAnalysis(lens, source, nullptr, {});
    check(resolved.computed == 0 && resolved.solved, "changed solve settings re-solve without tracking");
    // Feature settings from frame 0: everything is tracked again.
    CameraTrackJob retrack = job;
    retrack.features.settings.roundTrip = 0.4F;
    const CameraTrackRunResult tracked = runCameraTrackAnalysis(retrack, source, nullptr, {});
    check(tracked.computed == 36 && tracked.reused == 0 && tracked.solved, "changed feature settings track again");
    // A changed mask key at frame 20 invalidates frame 20 and every later one (chained keys).
    CameraTrackJob masked = job;
    masked.features.maskKey = [](std::int64_t frame) { return frame >= 20 ? std::uint64_t{77} : std::uint64_t{0}; };
    masked.features.mask = [](std::int64_t, int w, int h) { return std::vector<float>(static_cast<std::size_t>(w * h), 0.0F); };
    const CameraTrackRunResult partial = runCameraTrackAnalysis(masked, source, nullptr, {});
    check(partial.reused == 20 && partial.computed == 16, "a change at frame 20 recomputes from frame 20 on, not before");

    // Cancel and resume: the measured prefix stays and the next run continues.
    CameraTrackJob fresh = pictureJob(scene);
    std::atomic<bool> cancel{false};
    const CameraTrackRunResult cancelled = runCameraTrackAnalysis(fresh, source, &cancel, [&](const CameraTrackProgress& p) {
        if (p.stage == CameraTrackProgress::Stage::Tracking && p.done >= 12) {
            cancel = true;
        }
    });
    check(cancelled.cancelled && cancelled.analysis.features.frames.size() == 12 && cancelled.analysis.solve.isEmpty(),
          "cancel keeps the tracked prefix and no stale solve");
    fresh.previous = cancelled.analysis;
    fresh.features.previous = cancelled.analysis.features;
    const CameraTrackRunResult resumed = runCameraTrackAnalysis(fresh, source, nullptr, {});
    check(resumed.reused == 12 && resumed.computed == 24 && resumed.analysis.features == first.analysis.features &&
              resumed.analysis.solve == first.analysis.solve,
          "resume continues at frame 12 and gives exactly the uninterrupted result");
}

void testPictureCutsAndDropouts() {
    PictureScene scene = pictureScene(40);
    scene.cutAt = 22;
    scene.darkFirst = 10;
    scene.darkLast = 12;
    PictureSource source(scene);
    const CameraTrackRunResult result = runCameraTrackAnalysis(pictureJob(scene), source, nullptr, {});
    const FeatureTrackCache& features = result.analysis.features;
    bool dark = true;
    for (std::int64_t f = 10; f <= 12; ++f) {
        dark = dark && (features.at(f)->flags & CameraTrackFlags::Dark) && features.at(f)->points.empty() &&
               !result.analysis.solve.solvedAt(f);
    }
    check(dark, "dark frames: no features, no camera");
    check(features.at(13) && (features.at(13)->flags & CameraTrackFlags::SegmentStart),
          "after the dark frames a new segment starts");
    check(features.at(22) && (features.at(22)->flags & CameraTrackFlags::SceneCut) &&
              (features.at(22)->flags & CameraTrackFlags::SegmentStart),
          "the cut at frame 22 starts a new segment, flagged SceneCut");
    bool noCarry = true;
    std::int32_t before = 0;
    for (const FeatureObservation& point : features.at(21)->points) {
        before = std::max(before, point.id);
    }
    for (const FeatureObservation& point : features.at(22)->points) {
        noCarry = noCarry && point.id > before;
    }
    check(noCarry, "no track crosses the cut");
    check(result.analysis.solve.segments.size() == 3, "three segments: before the dark frames, before and after the cut");
    const std::vector<ClipMarker> markers = CameraTrackResults::markers(result.analysis.solve, 5);
    const bool cutMarker = std::any_of(markers.begin(), markers.end(), [](const ClipMarker& m) {
        return m.kind == ClipMarkerKind::SceneCut && m.sourceFrame == 22 && m.ownerNode == 5;
    });
    const bool gapMarker = std::any_of(markers.begin(), markers.end(), [](const ClipMarker& m) {
        return m.kind == ClipMarkerKind::Tracking && m.sourceFrame == 10 && m.frames == 3;
    });
    check(cutMarker && gapMarker, "markers: the cut and the gap of the dark frames");
}

void testMaskExclusion() {
    PictureScene scene = pictureScene(24);
    scene.mover = true;
    PictureSource source(scene);
    CameraTrackJob job = pictureJob(scene);
    // The mask port: white over the moving square (exclude it).
    job.features.mask = [](std::int64_t frame, int w, int h) {
        std::vector<float> mask(static_cast<std::size_t>(w * h), 0.0F);
        const double cx = 60.0 + 4.0 * static_cast<double>(frame);
        const double cy = 120.0 - 1.5 * static_cast<double>(frame);
        for (int y = 0; y < h; ++y) {
            for (int x = 0; x < w; ++x) {
                if (std::abs(x - cx) < 36.0 && std::abs(y - cy) < 36.0) {
                    mask[static_cast<std::size_t>(y * w + x)] = 1.0F;
                }
            }
        }
        return mask;
    };
    job.features.maskKey = [](std::int64_t frame) { return static_cast<std::uint64_t>(frame) + 1; };
    const CameraTrackRunResult result = runCameraTrackAnalysis(job, source, nullptr, {});
    bool outside = true;
    for (const FeatureFrame& frame : result.analysis.features.frames) {
        const double cx = 60.0 + 4.0 * static_cast<double>(frame.frame);
        const double cy = 120.0 - 1.5 * static_cast<double>(frame.frame);
        for (const FeatureObservation& point : frame.points) {
            outside = outside && !(std::abs(point.x - cx) < 30.0 && std::abs(point.y - cy) < 30.0);
        }
    }
    double position = 0.0;
    double rotation = 0.0;
    int count = 0;
    trajectoryError(result.analysis.solve, scene.truth, &position, &rotation, &count);
    std::printf("mask exclusion: %d solved, position %.3f m, rotation %.3f deg\n", count, position, rotation);
    check(outside, "no feature on the masked moving object");
    check(count == 24 && position < 0.1 && rotation < 1.0, "the moving object does not disturb the camera");
    // Inside mode: only inside the mask (here: the mover only) -> nothing static to solve.
    const std::vector<float> weights = featureWeights({0.0F, 0.25F, 1.0F}, false);
    const std::vector<float> inside = featureWeights({0.0F, 0.25F, 1.0F}, true);
    check(weights == std::vector<float>{1.0F, 0.75F, 0.0F} && inside == std::vector<float>{0.0F, 0.25F, 1.0F},
          "mask modes: exclude = 1 - mask, inside = mask");
}

// --- graph -------------------------------------------------------------------------

std::shared_ptr<const CameraTrackAnalysis> syntheticAnalysis() {
    const Truth truth = dollyTruth(10);
    CameraTrackAnalysis analysis;
    analysis.solve.rate = FrameRate(24, 1);
    analysis.solve.width = 640;
    analysis.solve.height = 360;
    analysis.solve.lens.focalMm = 35.0;
    for (std::size_t f = 0; f < truth.cameras.size(); ++f) {
        CameraTrackFrame frame = truth.cameras[f];
        frame.frame = static_cast<std::int64_t>(f);
        frame.focalMm = 35.0;
        frame.flags = f == 6 ? CameraTrackFlags::Blurred : CameraTrackFlags::Solved; // frame 6: a gap
        analysis.solve.frames.push_back(frame);
    }
    analysis.solve.segments.push_back({0, 9, true, 0.3, 5, 100, false});
    analysis.raw = analysis.solve;
    return std::make_shared<const CameraTrackAnalysis>(analysis);
}

void testGraph() {
    const EffectCatalog& catalog = EffectCatalog::instance();
    const EffectDefinition* tracker2d = catalog.find(QStringLiteral("transform.tracker"));
    const EffectDefinition* tracker3d = catalog.find(QStringLiteral("scene3d.cameraTracker"));
    const EffectDefinition* cameraDefinition = catalog.find(QStringLiteral("scene3d.camera"));
    require(tracker2d && tracker3d && cameraDefinition, "both trackers and Camera 3D exist");
    check(tracker2d->name() == QLatin1String("Camera Tracker (2D)") &&
              tracker3d->name() == QLatin1String("Camera Tracker (3D)"),
          "display names: Camera Tracker (2D) (id transform.tracker kept) and Camera Tracker (3D)");
    check(tracker3d->outputStream() == EffectStream::CameraTrack && tracker3d->group() == QLatin1String("Camera") &&
              tracker3d->parameters().size() == static_cast<std::size_t>(CameraTrackerValues::Count),
          "Camera Tracker (3D): CameraTrack stream, 3D > Camera, value layout");
    const std::optional<EffectPort> trackPort = cameraDefinition->port(EffectPorts::Motion);
    check(trackPort && trackPort->stream == EffectStream::CameraTrack && !trackPort->required,
          "Camera 3D: optional typed Track input");

    EffectStack stack;
    const auto add = [&stack](const char* id) {
        EffectInstance instance = EffectStack::instanceOf(QString::fromLatin1(id));
        require(!instance.effectId.isEmpty(), QStringLiteral("%1 exists").arg(QLatin1String(id)));
        const int index = stack.addUnconnected(std::move(instance));
        return stack.instances()[static_cast<std::size_t>(index)].nodeId;
    };
    const auto index = [&stack](int nodeId) { return stack.indexOfNode(nodeId); };
    const auto setValue = [&](int nodeId, int valueIndex, float value) {
        std::vector<float> values = stack.instances()[static_cast<std::size_t>(index(nodeId))].values;
        values[static_cast<std::size_t>(valueIndex)] = value;
        stack.setValues(index(nodeId), std::move(values));
    };
    const auto at = [](qint64 frame) {
        EffectContext context;
        context.totalFrames = 100;
        context.frame = frame;
        context.sourceFrame = frame;
        context.pictureAspect = 16.0F / 9.0F;
        return context;
    };
    const auto recipeAt = [&](qint64 frame) -> std::shared_ptr<const SceneRecipe> {
        const EffectChain chain = stack.chain(at(frame));
        return chain.media().size() == 1 ? chain.media()[0].scene : nullptr;
    };
    const auto cameraRow = [](const SceneRecipe& recipe) -> const SceneRecipeNode* {
        for (const SceneRecipeNode& node : recipe.nodes) {
            if (node.op == SceneOp::Camera) {
                return &node;
            }
        }
        return nullptr;
    };

    const int mesh = add("scene3d.mesh");
    const int camera = add("scene3d.camera");
    const int merge = add("scene3d.merge");
    const int render = add("scene3d.render");
    require(stack.connect(mesh, merge) && stack.connect(camera, merge, EffectPorts::Second) &&
                stack.connect(merge, render) && stack.connect(render, EffectStack::MediaOut) && stack.isConnected(),
            "Mesh + Camera -> Merge -> Render 3D");
    setValue(camera, SceneValues::TranslateZ, 5.0F);
    const std::shared_ptr<const SceneRecipe> untracked = recipeAt(3);
    require(untracked && cameraRow(*untracked), "a scene with a camera");
    const std::uint64_t untrackedHash = untracked->hash;
    check(cameraRow(*untracked)->values.size() == static_cast<std::size_t>(SceneValues::CameraFloats),
          "the Track Mode never reaches the recipe row");

    // Typed ports: the track goes only into a Track input.
    const int tracker = add("scene3d.cameraTracker");
    const int transform = add("transform.transform");
    check(!stack.canConnect(tracker, mesh, EffectPorts::Second) && !stack.canConnect(tracker, EffectStack::MediaOut, 0) &&
              !stack.canConnect(tracker, transform, EffectPorts::Motion) &&
              !stack.canConnect(tracker, transform, EffectPorts::Main) &&
              !stack.canConnect(mesh, camera, EffectPorts::Motion),
          "wrong wires bounce off the CameraTrack stream");
    check(stack.bestPort(tracker, camera) == EffectPorts::Motion, "auto-routing puts the track into the Track input");
    check(recipeAt(3)->hash == untrackedHash, "an unconnected tracker changes nothing (hash)");

    // Connected but not analysed: the camera keeps its own values, so wiring
    // never blanks the picture or locks the 3D view.
    require(stack.connect(tracker, camera, EffectPorts::Motion), "tracker -> Camera 3D Track");
    check(recipeAt(3) && recipeAt(3)->hash == untrackedHash && stack.sceneAtOutput(at(3)) &&
              !CameraTrackResults::trackDrivesPose(stack, camera, 3),
          "a wired but unanalysed tracker leaves picture, hash and 3D view as without it");
    {
        // An analysis without any solved frame (failed solve) counts as none.
        auto failed = std::make_shared<CameraTrackAnalysis>(*syntheticAnalysis());
        for (CameraTrackFrame& frame : failed->solve.frames) {
            frame.flags = CameraTrackFlags::Blurred;
        }
        stack.setCameraTrack(index(tracker), failed);
        check(recipeAt(3) && recipeAt(3)->hash == untrackedHash, "a solve without any camera is no track");
        stack.setCameraTrack(index(tracker), nullptr);
    }
    // Bypassed tracker: as if none were wired.
    stack.setEnabled(index(tracker), false);
    check(recipeAt(3) && recipeAt(3)->hash == untrackedHash, "a bypassed tracker leaves the camera untouched");
    stack.setEnabled(index(tracker), true);

    // Analysed: Follow puts the tracked pose and field of view on the camera.
    const std::shared_ptr<const CameraTrackAnalysis> analysis = syntheticAnalysis();
    stack.setCameraTrack(index(tracker), analysis);
    const std::shared_ptr<const SceneRecipe> followed = recipeAt(3);
    require(followed && cameraRow(*followed), "a tracked camera renders");
    const CameraTrackFrame& tracked = *analysis->solve.solvedAt(3);
    const SceneRecipeNode& row = *cameraRow(*followed);
    const M3 rowRotation = CameraGeometry::eulerRotation(
        {row.values[SceneValues::RotateX], row.values[SceneValues::RotateY], row.values[SceneValues::RotateZ]},
        static_cast<int>(row.values[SceneValues::RotationOrderChoice]));
    double rotationError = 0.0;
    for (int k = 0; k < 9; ++k) {
        rotationError = std::max(rotationError, std::abs(rowRotation.m[static_cast<std::size_t>(k)] -
                                                         tracked.rotation[static_cast<std::size_t>(k)]));
    }
    const double positionError = norm(V3{row.values[SceneValues::TranslateX], row.values[SceneValues::TranslateY],
                                         row.values[SceneValues::TranslateZ]} - positionOf(tracked));
    CameraOptics optics;
    optics.focalLengthMm = row.values[SceneValues::FocalLength];
    optics.filmbackWidthMm = row.values[SceneValues::FilmbackWidth];
    optics.filmbackHeightMm = row.values[SceneValues::FilmbackHeight];
    const double fov = horizontalFieldOfView(optics, 1600, 900);
    const double trackedFov = CameraTrackBinding::horizontalFieldOfView(analysis->solve, tracked);
    check(rotationError < 1e-5 && positionError < 1e-5 && std::abs(fov - trackedFov) < 1e-3,
          QStringLiteral("Follow: pose and field of view from the track (%1 vs %2 deg)").arg(fov).arg(trackedFov));
    check(followed->hash != recipeAt(4)->hash, "each frame's tracked pose is part of the recipe hash");
    check(!recipeAt(6), "a frame without a solved camera stays a gap");
    {
        // The 3D view is never locked by a gap: it holds the nearest solved
        // pose (frame 5 or 7; the earlier wins a tie).
        const std::shared_ptr<const SceneRecipe> viewed = stack.sceneAtOutput(at(6));
        const CameraTrackFrame* held = analysis->solve.nearestSolved(6);
        const SceneRecipeNode* viewRow = viewed ? cameraRow(*viewed) : nullptr;
        check(viewRow && held && held->frame != 6 &&
                  norm(V3{viewRow->values[SceneValues::TranslateX], viewRow->values[SceneValues::TranslateY],
                          viewRow->values[SceneValues::TranslateZ]} - positionOf(*held)) < 1e-5 &&
                  stack.sceneAtOutput(at(3)) && stack.sceneAtOutput(at(3))->nodes.size() == followed->nodes.size(),
              "the 3D view holds the nearest solved camera in a gap");
        check(CameraTrackResults::trackDrivesPose(stack, camera, 3), "Follow: the gizmo must not move the camera");
    }

    // Track + Offset: the camera's own transform after the tracked pose.
    setValue(camera, SceneValues::CameraFloats, static_cast<float>(CameraTrackModeValues::Offset));
    setValue(camera, SceneValues::TranslateZ, 0.5F);
    const SceneRecipeNode* offsetRow = cameraRow(*recipeAt(3));
    const V3 expected = positionOf(tracked) + rotationOf(tracked) * V3{0.0, 0.0, 0.5};
    check(offsetRow && norm(V3{offsetRow->values[SceneValues::TranslateX], offsetRow->values[SceneValues::TranslateY],
                                offsetRow->values[SceneValues::TranslateZ]} - expected) < 1e-5,
          "Track + Offset: an offset in the tracked camera's space");

    // Camera Manager: a tracked camera in a slot works, its gap stays a gap.
    {
        EffectStack managed = stack;
        EffectInstance manager = EffectStack::instanceOf(QStringLiteral("scene3d.cameraManager"));
        const int managerId = managed.instances()[static_cast<std::size_t>(managed.addUnconnected(std::move(manager)))].nodeId;
        require(managed.connect(camera, managerId, 0) && managed.connect(managerId, render, EffectPorts::CameraDock),
                "tracked camera in a Camera Manager slot");
        const EffectChain chain = managed.chain(at(3));
        const bool rendered = chain.media().size() == 1 && chain.media()[0].scene && cameraRow(*chain.media()[0].scene);
        check(rendered && managed.chain(at(6)).media().empty(), "Camera Manager + tracked camera: picture, and the gap");
    }

    // Lens distortion: "From track" takes the solved lens while the tracker
    // drives the camera, Manual the camera's own values, Off none; a camera
    // without distortion keeps its row (and hash) as before.
    setValue(camera, SceneValues::CameraFloats, static_cast<float>(CameraTrackModeValues::Follow));
    setValue(camera, SceneValues::TranslateZ, 5.0F);
    const std::array<float, 4> pinhole{0.0F, 0.0F, 0.0F, 0.0F};
    check(cameraRow(*recipeAt(3))->lens == pinhole, "no distortion solved: a pinhole row");
    {
        CameraTrackAnalysis distorted = *analysis;
        distorted.solve.lens.k1 = -0.05;
        distorted.solve.lens.p2 = 0.001;
        stack.setCameraTrack(index(tracker), std::make_shared<const CameraTrackAnalysis>(distorted));
    }
    check(cameraRow(*recipeAt(3))->lens == std::array<float, 4>{-0.05F, 0.0F, 0.0F, 0.001F},
          "From track: the solved distortion goes with the tracked camera");
    setValue(camera, CameraLensValues::Mode, static_cast<float>(CameraLensValues::Off));
    check(cameraRow(*recipeAt(3))->lens == pinhole, "Lens Distortion Off: a pinhole whatever was solved");
    setValue(camera, CameraLensValues::Mode, static_cast<float>(CameraLensValues::Manual));
    setValue(camera, CameraLensValues::K1, -0.1F);
    check(cameraRow(*recipeAt(3))->lens == std::array<float, 4>{-0.1F, 0.0F, 0.0F, 0.0F},
          "Manual: the camera's own K1..P2");
    setValue(camera, CameraLensValues::K1, 0.0F);
    setValue(camera, CameraLensValues::Mode, static_cast<float>(CameraLensValues::FromTrack));
    stack.setCameraTrack(index(tracker), analysis);

    // Baked: the camera's own values, the input ignored -> the untracked hash.
    setValue(camera, SceneValues::TranslateZ, 5.0F);
    setValue(camera, SceneValues::CameraFloats, static_cast<float>(CameraTrackModeValues::Baked));
    check(recipeAt(3) && recipeAt(3)->hash == untrackedHash, "Baked ignores the track input");
    // A baked camera with Manual distortion: the lens enters the row (and
    // only then the hash); zero Manual values change nothing.
    setValue(camera, CameraLensValues::Mode, static_cast<float>(CameraLensValues::Manual));
    check(recipeAt(3)->hash == untrackedHash, "Manual without values: hash unchanged");
    setValue(camera, CameraLensValues::K1, -0.08F);
    check(cameraRow(*recipeAt(3))->lens[0] == -0.08F && recipeAt(3)->hash != untrackedHash,
          "Manual distortion is part of the recipe");
    setValue(camera, CameraLensValues::K1, 0.0F);
    setValue(camera, CameraLensValues::Mode, static_cast<float>(CameraLensValues::FromTrack));

    // Serialisation: the analysis and the wiring survive the project file.
    const EffectStack loaded = EffectStack::fromJson(stack.toJson());
    check(loaded == stack, "the stack with a Camera Tracker (3D) analysis survives JSON");
}

void testBake() {
    EffectStack stack;
    const auto add = [&stack](const char* id) {
        const int index = stack.addUnconnected(EffectStack::instanceOf(QString::fromLatin1(id)));
        return stack.instances()[static_cast<std::size_t>(index)].nodeId;
    };
    const int tracker = add("scene3d.cameraTracker");
    const int camera = add("scene3d.camera");
    const int other = add("scene3d.camera");
    require(stack.connect(tracker, camera, EffectPorts::Motion), "tracker -> camera");
    const std::shared_ptr<const CameraTrackAnalysis> analysis = syntheticAnalysis();
    stack.setCameraTrack(stack.indexOfNode(tracker), analysis);
    // A key of the user outside the solved range stays.
    {
        EffectInstance node = stack.instances()[static_cast<std::size_t>(stack.indexOfNode(camera))];
        node.animation.setKey(SceneValues::TranslateX, 50, 9.0F);
        node.animation.setKey(SceneValues::TranslateX, 4, 3.0F); // inside: replaced
        stack.setNodeData(stack.indexOfNode(camera), node.values, node.animation, nullptr);
    }
    const EffectStack before = stack;
    check(CameraTrackResults::trackedCameras(stack, tracker) == std::vector<int>{camera}, "the cameras on the tracker");
    const CameraTrackResults::Bake bake = CameraTrackResults::bake(&stack, tracker, 16.0F / 9.0F);
    const EffectInstance& baked = stack.instances()[static_cast<std::size_t>(stack.indexOfNode(camera))];
    require(bake.ok && bake.cameras == 1 && bake.keys > 0, "Bake to Keyframes writes keys");
    check(std::lround(baked.values[SceneValues::CameraFloats]) == CameraTrackModeValues::Baked,
          "the baked camera switches to Baked");
    check(baked.animation.hasKey(SceneValues::TranslateX, 50) &&
              std::abs(baked.animation.track(SceneValues::TranslateX)->valueAt(4) -
                       static_cast<float>(analysis->solve.solvedAt(4)->position[0])) < 1e-3,
          "keys outside the solved range stay, inside they come from the track");
    // The baked camera matches Follow at every solved frame.
    double worst = 0.0;
    const EffectDefinition* definition = EffectCatalog::instance().find(CameraTrackResults::CameraId);
    for (const CameraTrackFrame& frame : analysis->solve.frames) {
        if (!frame.solved()) {
            continue;
        }
        const std::vector<float> values = definition->normalizedValues(baked.valuesAt(frame.frame));
        const std::vector<float> follow = CameraTrackBinding::trackedCameraValues(
            definition->normalizedValues(before.instances()[static_cast<std::size_t>(before.indexOfNode(camera))].values),
            analysis->solve, frame, CameraTrackModeValues::Follow, 16.0F / 9.0F);
        for (const int valueIndex : CameraTrackBinding::bakedValueIndices()) {
            if (valueIndex >= SceneValues::RotateX && valueIndex <= SceneValues::RotateZ) {
                continue; // compared as rotations below
            }
            worst = std::max(worst, static_cast<double>(std::abs(values[static_cast<std::size_t>(valueIndex)] -
                                                                 follow[static_cast<std::size_t>(valueIndex)])));
        }
        const M3 a = CameraGeometry::eulerRotation(
            {values[SceneValues::RotateX], values[SceneValues::RotateY], values[SceneValues::RotateZ]}, 0);
        double rotation = 0.0;
        for (int k = 0; k < 9; ++k) {
            rotation = std::max(rotation, std::abs(a.m[static_cast<std::size_t>(k)] - frame.rotation[static_cast<std::size_t>(k)]));
        }
        worst = std::max(worst, rotation);
    }
    check(worst < 2e-3, QStringLiteral("the baked keys reproduce the track (%1)").arg(worst));
    check(stack.instances()[static_cast<std::size_t>(stack.indexOfNode(other))] ==
              before.instances()[static_cast<std::size_t>(before.indexOfNode(other))],
          "a camera without the tracker is not baked");
    check(!bake.lens && std::lround(baked.values[CameraLensValues::Mode]) == CameraLensValues::FromTrack,
          "no solved distortion: the lens values stay");

    // Undo Bake lives in the project: saved, loaded, after other edits, and
    // step by step for several bakes.
    check(CameraTrackResults::undoableBakes(stack, tracker) == 1, "one bake to undo");
    EffectStack project = EffectStack::fromJson(stack.toJson());
    check(project == stack && CameraTrackResults::undoableBakes(project, tracker) == 1,
          "the bake history is saved with the project");
    // An edit of a value the bake does not touch, after the bake.
    {
        const int cameraIndex = project.indexOfNode(camera);
        std::vector<float> values = project.instances()[static_cast<std::size_t>(cameraIndex)].values;
        values[SceneValues::NearClip] = 0.5F;
        project.setValues(cameraIndex, std::move(values));
    }
    // A second bake, now with a solved lens distortion.
    {
        CameraTrackAnalysis distorted = *analysis;
        distorted.solve.lens.k1 = -0.06;
        distorted.solve.lens.k2 = 0.01;
        project.setCameraTrack(project.indexOfNode(tracker), std::make_shared<const CameraTrackAnalysis>(distorted));
    }
    const CameraTrackResults::Bake second = CameraTrackResults::bake(&project, tracker, 16.0F / 9.0F);
    const EffectInstance& rebaked = project.instances()[static_cast<std::size_t>(project.indexOfNode(camera))];
    check(second.ok && second.lens && CameraTrackResults::undoableBakes(project, tracker) == 2 &&
              std::lround(rebaked.values[CameraLensValues::Mode]) == CameraLensValues::Manual &&
              rebaked.values[CameraLensValues::K1] == -0.06F && rebaked.values[CameraLensValues::K2] == 0.01F,
          "a bake with a solved distortion writes it as the camera's Manual lens (two bakes to undo)");
    const EffectStack afterSecond = project;
    const CameraTrackResults::UndoBake first = CameraTrackResults::undoBake(&project, tracker);
    const EffectInstance& once = project.instances()[static_cast<std::size_t>(project.indexOfNode(camera))];
    check(first.ok && first.restored == 1 && first.remaining == 1 &&
              std::lround(once.values[CameraLensValues::Mode]) == CameraLensValues::FromTrack &&
              once.animation == baked.animation,
          "Undo Bake takes back the newest bake only");
    const CameraTrackResults::UndoBake both = CameraTrackResults::undoBake(&project, tracker);
    const EffectInstance& restored = project.instances()[static_cast<std::size_t>(project.indexOfNode(camera))];
    const EffectInstance& original = before.instances()[static_cast<std::size_t>(before.indexOfNode(camera))];
    std::vector<float> expectedValues = original.values;
    expectedValues[SceneValues::NearClip] = 0.5F;
    check(both.ok && both.remaining == 0 && restored.animation == original.animation &&
              restored.values == expectedValues &&
              !project.instances()[static_cast<std::size_t>(project.indexOfNode(tracker))].bakeHistory,
          "the second Undo Bake restores the original keys and values; the later edit stays");
    check(!CameraTrackResults::undoBake(&project, tracker).ok, "nothing left to undo");
    // A camera deleted after the bake is skipped, the others come back.
    {
        EffectStack removed = afterSecond;
        removed.remove(removed.indexOfNode(camera));
        const CameraTrackResults::UndoBake skipped = CameraTrackResults::undoBake(&removed, tracker);
        check(skipped.ok && skipped.missing == 1 && skipped.restored == 0 && skipped.remaining == 1,
              "Undo Bake skips a deleted camera");
    }
    stack = before;

    // Results: apply / clear / realign / needsSolve.
    CameraTrackAnalysis stored = *analysis;
    const CameraTrackResults::Applied applied = CameraTrackResults::apply(&stack, tracker, stored);
    check(applied.ok && applied.solved == 9 && !applied.markers.empty(), "apply stores the analysis with gap markers");
    check(!CameraTrackResults::needsSolve(stack, tracker, 16.0F / 9.0F), "no features: nothing to solve");
    check(CameraTrackResults::clear(&stack, tracker) &&
              !stack.instances()[static_cast<std::size_t>(stack.indexOfNode(tracker))].cameraTrack,
          "clear removes the analysis");
}

void testOverlay() {
    // A solved synthetic shot: every feature's 3D point projects back onto it.
    const Truth truth = dollyTruth(12);
    CameraTrackAnalysis analysis;
    analysis.features = project(truth, 0.0);
    analysis.raw = solveCameraTrack(analysis.features, solveSettings(truth), FrameRate(24, 1));
    analysis.solve = alignCameraTrack(analysis.raw, alignFor(truth));
    auto shared = std::make_shared<const CameraTrackAnalysis>(analysis);
    CameraTrackOverlay overlay;
    overlay.setAnalysis(shared, 2.0);
    overlay.setFrame(5);
    const QSize picture(1280, 720); // twice the analysis size
    const FeatureFrame& frame = *analysis.features.at(5);
    double worst = 0.0;
    int compared = 0;
    for (const FeatureObservation& o : frame.points) {
        const CameraTrackPoint* point = analysis.solve.point(o.id);
        if (!point) {
            continue;
        }
        const std::optional<QPointF> projected = overlay.projectToPicture(point->position.data(), picture);
        const QPointF tracked = overlay.featureInPicture(o.x, o.y, picture);
        if (projected) {
            worst = std::max(worst, std::hypot(projected->x() - tracked.x(), projected->y() - tracked.y()));
            ++compared;
        }
    }
    check(compared > 50 && worst < 0.1, QStringLiteral("overlay: 3D points project onto their features (%1 px)").arg(worst));
    const FeatureObservation& first = frame.points.front();
    check(overlay.featureAt(overlay.featureInPicture(first.x + 1.0F, first.y, picture), picture, 6.0) == first.id &&
              overlay.featureAt(QPointF(-50, -50), picture, 6.0) == -1,
          "overlay: a click picks the nearest feature");
    check(overlay.featureInPicture(0.0F, 0.0F, picture) == QPointF(1.0, 1.0), "overlay: analysis pixel centres scale to the picture");
    check(overlay.statusText().contains(QLatin1String("solved")) && overlay.errorOf(first.id) >= 0.0 &&
              overlay.errorOf(first.id) < 0.05,
          "overlay: status and per-feature reprojection error");
    // Painting: the frame's geometry is built once and reused while only
    // the view moves; the picture is the same either way.
    {
        const auto render = [&](const ViewerTransform& view, int frameNumber) {
            overlay.setFrame(frameNumber);
            QImage image(800, 450, QImage::Format_ARGB32_Premultiplied);
            image.fill(Qt::black);
            QPainter painter(&image);
            overlay.paint(painter, ViewerMapping(view, picture, image.size()));
            return image;
        };
        const int before = overlay.rebuilds();
        const QImage first = render(ViewerTransform(), 5);
        const QImage again = render(ViewerTransform(), 5);
        ViewerTransform panned;
        panned.pan = QPointF(40.0, -12.0);
        panned.zoom = 2.0;
        const QImage moved = render(panned, 5);
        // The viewer hands the analysis over on every update: the same one
        // keeps the geometry.
        overlay.setAnalysis(shared, 2.0);
        render(ViewerTransform(), 5);
        check(overlay.rebuilds() == before + 1 && first == again && moved != first,
              QStringLiteral("overlay: pan / zoom reuse the frame's geometry (%1 builds)").arg(overlay.rebuilds() - before));
        const QImage next = render(ViewerTransform(), 6);
        overlay.setSelected(first.isNull() ? -1 : frame.points.front().id);
        const QImage picked = render(ViewerTransform(), 6);
        check(overlay.rebuilds() == before + 3 && next != first && picked != next,
              "overlay: a new frame or selection rebuilds");
        // Features are drawn where they are and in the colour of their error
        // (green: all projected within half the threshold here).
        const FeatureObservation& probe = frame.points[frame.points.size() / 2];
        overlay.setSelected(-1);
        const QImage plain = render(ViewerTransform(), 5);
        const ViewerMapping mapping(ViewerTransform(), picture, plain.size());
        const QPointF at = mapping.toWidget(overlay.featureInPicture(probe.x, probe.y, picture));
        bool green = false;
        for (int dy = -4; dy <= 4 && !green; ++dy) {
            for (int dx = -4; dx <= 4 && !green; ++dx) {
                const QColor c = plain.pixelColor(qRound(at.x()) + dx, qRound(at.y()) + dy);
                green = c.green() > 120 && c.red() < c.green() && c.blue() < c.green() + 40 && c.red() < 160;
            }
        }
        check(green, "overlay: a well-solved feature is drawn green at its position");
        // Speed: a frame with 400 features, trails and error lines.
        const auto started = std::chrono::steady_clock::now();
        for (int i = 0; i < 20; ++i) {
            render(i % 2 ? panned : ViewerTransform(), 5);
        }
        const double cached = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count() / 20.0;
        const auto rebuilt = std::chrono::steady_clock::now();
        for (int i = 0; i < 20; ++i) {
            render(ViewerTransform(), 2 + i % 8);
        }
        const double scrubbing = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - rebuilt).count() / 20.0;
        std::printf("  overlay paint: %.2f ms (view moves), %.2f ms (scrubbing, %zu features)\n", cached, scrubbing,
                    frame.points.size());
    }
    overlay.setFrame(500);
    check(overlay.statusText().contains(QLatin1String("outside")), "overlay: status outside the analysed range");
}

} // namespace

// The footage a tracker analyses (TrackSource): what feeds its Source input,
// followed upstream to Media In or a Media node; open = Media In (projects
// from before the port). One rule for the analysis (footageReader), the Node
// Viewer and the info lines; refusals say why.
void testTrackSource() {
    for (const char* id : {"transform.tracker", "scene3d.cameraTracker"}) {
        const EffectDefinition* definition = EffectCatalog::instance().find(QString::fromLatin1(id));
        const std::optional<EffectPort> source = definition ? definition->port(EffectPorts::Main) : std::nullopt;
        require(source && source->stream == EffectStream::Image && !source->required &&
                    source->label == QLatin1String("Source") && definition->hasPort(EffectPorts::Mask),
                QStringLiteral("%1: an optional Source picture input beside the Analysis Mask").arg(id));
    }
    EffectStack stack;
    const auto add = [&stack](const char* id) {
        const int index = stack.addUnconnected(EffectStack::instanceOf(QString::fromLatin1(id)));
        return stack.instances()[static_cast<std::size_t>(index)].nodeId;
    };
    const int tracker = add("scene3d.cameraTracker");
    QTemporaryDir dir;
    const QString plate = dir.filePath(QStringLiteral("plate_hq.mov"));
    require(QFile(plate).open(QIODevice::WriteOnly), "temporary plate file");
    const int media = [&] {
        EffectInstance node = EffectStack::instanceOf(QStringLiteral("composite.media"));
        node.media = plate;
        const int index = stack.addUnconnected(std::move(node));
        return stack.instances()[static_cast<std::size_t>(index)].nodeId;
    }();
    const int grade = add("blur.gaussian");
    const int background = add("composite.background");
    {
        const int index = stack.indexOfNode(media);
        EffectInstance node = stack.instances()[static_cast<std::size_t>(index)];
        std::vector<float> values = node.values;
        values[1] = 12.0F; // Time Offset
        stack.setValues(index, values);
    }

    TrackSource open = trackSource(stack, tracker);
    check(open.kind == TrackSource::Kind::Clip && !open.wired && open.footage == EffectStack::MediaIn,
          "Source open: the clip (Media In), as before the port");
    require(stack.connect(EffectStack::MediaIn, tracker, EffectPorts::Main), "Media In -> Source");
    check(trackSource(stack, tracker).wired && trackSource(stack, tracker).kind == TrackSource::Kind::Clip,
          "Media In wired: the clip");
    require(stack.connect(media, tracker, EffectPorts::Main), "Media node -> Source");
    const TrackSource fromMedia = trackSource(stack, tracker);
    check(fromMedia.kind == TrackSource::Kind::Media && fromMedia.footage == media && fromMedia.frameOffset == 12 &&
              fromMedia.describe().contains("plate_hq.mov"),
          "a Media node: its file and its Time Offset");
    require(stack.connect(media, grade) && stack.connect(grade, tracker, EffectPorts::Main), "Media -> Grade -> Source");
    const TrackSource through = trackSource(stack, tracker);
    check(through.footage == fromMedia.footage && through.throughEffects &&
              through.describe().contains(QLatin1String("not analyzed")),
          "effects between footage and tracker: the footage, and the info says the effects are not analysed");
    require(stack.connect(background, tracker, EffectPorts::Main), "Background -> Source");
    const TrackSource generator = trackSource(stack, tracker);
    check(generator.kind == TrackSource::Kind::None && generator.reason.contains(QLatin1String("Background")),
          "a generator has no footage: refused with its name");
    check(viewNode(stack, tracker).content == NodeView::Content::Nothing &&
              viewNode(stack, tracker).note.contains(QLatin1String("no footage")),
          "Node Viewer: no footage, no picture, and why");

    // The reader the analysis opens (frontend, shared by 2D and 3D).
    const QString clipFile = dir.filePath(QStringLiteral("clip.mov"));
    require(QFile(clipFile).open(QIODevice::WriteOnly), "temporary clip file");
    TimelineClip clip;
    clip.id = 1;
    clip.sourcePath = clipFile.toStdString();
    clip.sourceRate = FrameRate(25, 1);
    clip.sourceFrameCount = 50;
    clip.durationFrames = 50;
    LumaFrameReader::Options options;
    QString reason;
    check(!TrackerResults::footageReader(stack, tracker, clip, FrameRate(25, 1), FrameRateConversion::Nearest, {},
                                         &options, &reason) &&
              reason.contains(QLatin1String("Background")),
          "footageReader: a generator at Source is refused with the reason (shown in the panel)");
    require(stack.connect(EffectStack::MediaIn, tracker, EffectPorts::Main), "Media In -> Source again");
    check(TrackerResults::footageReader(stack, tracker, clip, FrameRate(25, 1), FrameRateConversion::Nearest, {},
                                        &options, &reason) &&
              options.path == clipFile && options.sourceRate == FrameRate(25, 1) && options.frameOffset == 0,
          "footageReader: Media In reads the clip's file in its own timebase");
    TimelineClip composition = clip;
    composition.sourcePath = CompositionSourcePath;
    check(!TrackerResults::footageReader(stack, tracker, composition, FrameRate(25, 1), FrameRateConversion::Nearest,
                                         {}, &options, &reason) &&
              reason.contains(QLatin1String("Composition")),
          "footageReader: Media In of a Composition clip is refused (an empty picture), with a hint");
    // The Media node's file, with the bin's timebase and its offset.
    EffectStack local = stack;
    require(local.connect(media, tracker, EffectPorts::Main), "Media node -> Source");
    check(!TrackerResults::footageReader(local, tracker, composition, FrameRate(25, 1),
                                         FrameRateConversion::Nearest, {}, &options, &reason) &&
              reason.contains(QLatin1String("Media Bin")),
          "footageReader: media missing from the bin is refused");
    const QHash<QString, MediaTimebase> bin{{plate, MediaTimebase{FrameRate(30000, 1001), 300}}};
    check(TrackerResults::footageReader(local, tracker, composition, FrameRate(25, 1),
                                        FrameRateConversion::Nearest, bin, &options, &reason) &&
              options.path == plate && options.sourceRate == FrameRate(30000, 1001) &&
              options.sourceFrameCount == 300 && options.frameOffset == 12,
          "footageReader: a Media node in a Composition clip reads its own file, timebase and offset");
    const NodeView view = viewNode(local, tracker);
    check(view.content == NodeView::Content::Picture && view.pictureOf == media &&
              view.graph.sourceOf(EffectStack::MediaOut) == media,
          "Node Viewer: a tracker shows the footage at its Source (the Media node), not Media In");
    const EffectContext context;
    bool sourceLine = false;
    for (const NodeInfoLine& line : nodeInfo(stack, tracker, context)) {
        sourceLine = sourceLine || (line.label == QLatin1String("Source") && line.value.startsWith("Media In"));
    }
    check(sourceLine, "info lines name the analysed footage");

    // Adding a tracker into the path never breaks the picture: it taps it.
    EffectStack chain;
    chain.append(EffectStack::instanceOf(QStringLiteral("blur.gaussian")));
    const EffectChain before = chain.chain({});
    chain.insert(chain.size(), EffectStack::instanceOf(QStringLiteral("transform.tracker")));
    const EffectInstance& added = chain.instances().back();
    check(chain.chain({}) == before && !chain.isRendered(chain.size() - 1) &&
              added.input == chain.instances().front().nodeId,
          "insert: a tracker taps the picture at that point (Source) and stays off the render path");
    std::printf("track source: open/Media In/Media node/through effects/generator, reader, viewer, insert ok\n");
}


// Pre-rendered frames: the benchmark times the analysis, not the ray caster.
class CachedSource final : public TrackFrameSource {
public:
    explicit CachedSource(std::vector<LumaImage> frames) : frames_(std::move(frames)) {}
    std::optional<LumaImage> luma(std::int64_t frame) override { return frames_[static_cast<std::size_t>(frame)]; }
    std::int64_t sourceFrameOf(std::int64_t frame) const override { return frame; }
    std::uint64_t identity() const override { return 0xBE7C4; }

private:
    std::vector<LumaImage> frames_;
};

// Where Analyze spends its time at the default analysis size (540p), the
// default feature settings and a moving camera; plus saving and loading the
// result (the "cameraTrack" of the project). Prints the phases; checks only
// that the measured phases add up and that the run stays correct.
void testPerformance() {
    PictureScene scene;
    scene.truth.width = 960;
    scene.truth.height = 540;
    scene.truth.lens.focalMm = 24.0;
    const int frames = 40;
    for (int f = 0; f < frames; ++f) {
        const double t = static_cast<double>(f) / (frames - 1);
        scene.truth.cameras.push_back(cameraAt(f, {-0.6 + 1.2 * t, 1.6, 1.0 - 1.4 * t}, 8.0 * t, -14.0));
    }
    std::vector<LumaImage> pictures(static_cast<std::size_t>(frames));
    {
        std::vector<std::thread> threads;
        const unsigned workers = std::max(2U, std::thread::hardware_concurrency());
        for (unsigned w = 0; w < workers; ++w) {
            threads.emplace_back([&, w] {
                for (int f = static_cast<int>(w); f < frames; f += static_cast<int>(workers)) {
                    pictures[static_cast<std::size_t>(f)] = scene.render(f);
                }
            });
        }
        for (std::thread& thread : threads) {
            thread.join();
        }
    }
    CachedSource source(std::move(pictures));
    CameraTrackJob job;
    job.features.firstFrame = 0;
    job.features.lastFrame = frames - 1;
    job.features.settings.analysisHeight = 0;
    job.solve = solveSettings(scene.truth);
    job.align.ground = CameraGroundMode::Auto;
    job.align.cameraHeight = 1.6;
    job.rate = FrameRate(24, 1);
    // Best of three fresh runs (the machine's noise, not the code's).
    CameraTrackRunResult run;
    double wall = 1e300;
    for (int attempt = 0; attempt < 3; ++attempt) {
        const auto started = std::chrono::steady_clock::now();
        CameraTrackRunResult attemptResult = runCameraTrackAnalysis(job, source, nullptr, {});
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - started).count();
        if (ms < wall) {
            wall = ms;
            run = std::move(attemptResult);
        }
    }
    const CameraTrackTimings& t = run.timings;
    double position = 0.0;
    double rotation = 0.0;
    int count = 0;
    trajectoryError(run.analysis.solve, scene.truth, &position, &rotation, &count);

    const auto jsonStart = std::chrono::steady_clock::now();
    const QByteArray saved = QJsonDocument(run.analysis.toJson()).toJson(QJsonDocument::Compact);
    const double saveMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - jsonStart).count();
    const auto loadStart = std::chrono::steady_clock::now();
    const CameraTrackAnalysis loaded = CameraTrackAnalysis::fromJson(QJsonDocument::fromJson(saved).object());
    const double loadMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - loadStart).count();

    std::printf("performance 960x540, %d frames, %d features: %.0f ms (%.1f ms/frame)\n", frames,
                job.features.settings.featureCount, wall, wall / frames);
    std::printf("  read+pyramid %.0f | detect %.0f | flow %.0f | epipolar %.0f | cut %.0f | solve %.0f | align %.1f ms\n",
                t.read, t.detect, t.flow, t.epipolar, t.cut, t.solve, t.align);
    std::printf("  project JSON %.0f KiB: save %.1f ms, load %.1f ms; %d/%d solved, %.3f px, %.3f m, %.3f deg\n",
                saved.size() / 1024.0, saveMs, loadMs, count, frames, run.analysis.solve.error, position, rotation);
    const double phases = t.tracking() + t.solve + t.align;
    check(phases <= wall * 1.01 + 1.0 && phases >= wall * 0.85,
          QStringLiteral("the phases cover the run (%1 of %2 ms)").arg(phases).arg(wall));
    check(count == frames && run.analysis.solve.error < 0.8 && position < 0.08 && rotation < 0.8,
          QStringLiteral("benchmark scene solved (%1 px, %2 m, %3 deg)").arg(run.analysis.solve.error).arg(position).arg(rotation));
    check(loaded == run.analysis, "the analysis survives the project file unchanged (bit for bit)");
    // A long shot: the bundle adjustment at its keyframe limit (the solve
    // grows with the keyframes, the tracking only with the frames).
    {
        // A truck along a long street: ground and facades over 60 m, the
        // camera travels 40 m, points come and go (many keyframes).
        Truth truth;
        {
            Noise noise(23);
            for (int i = 0; i < 2400; ++i) {
                const double x = -30.0 + 60.0 * noise.uniform();
                switch (i % 3) {
                case 0: truth.points.push_back({x, 0.0, -2.0 - 10.0 * noise.uniform()}); break;
                case 1: truth.points.push_back({x, 6.0 * noise.uniform(), -12.0}); break;
                default: truth.points.push_back({x, 4.0 * noise.uniform(), -4.0 - 3.0 * noise.uniform()}); break;
                }
            }
            truth.lens.focalMm = 35.0;
            for (int f = 0; f < 600; ++f) {
                const double t = static_cast<double>(f) / 599.0;
                truth.cameras.push_back(cameraAt(f, {-20.0 + 40.0 * t, 1.7, 0.0}, 6.0 * std::sin(6.0 * t), -9.0));
            }
        }
        const FeatureTrackCache features = project(truth, 0.3);
        for (const bool focal : {false, true}) {
            CameraSolveSettings settings = solveSettings(truth);
            settings.solveFocal = focal;
            settings.focalMm = focal ? truth.lens.focalMm * 1.1 : truth.lens.focalMm;
            const auto solveStart = std::chrono::steady_clock::now();
            const CameraTrackData raw = solveCameraTrack(features, settings, FrameRate(24, 1), nullptr, {});
            const double solveMs =
                std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - solveStart).count();
            const CameraTrackData aligned = alignCameraTrack(raw, alignFor(truth), nullptr);
            double longPosition = 0.0;
            double longRotation = 0.0;
            int longCount = 0;
            trajectoryError(aligned, truth, &longPosition, &longRotation, &longCount);
            std::printf("  long shot (600 frames, %d keyframes, focal %s): solve %.0f ms, %.3f px, %.4f m, %.3f deg, %.2f mm\n",
                        raw.segments.empty() ? 0 : raw.segments.front().keyframes, focal ? "solved" : "fixed", solveMs,
                        raw.error, longPosition, longRotation, raw.lens.focalMm);
            // Drift below 0.5 % of the 40 m travelled (the alignment pins
            // only the first camera).
            check(longCount == 600 && longPosition < 0.2 && longRotation < 0.3 &&
                      std::abs(raw.lens.focalMm - truth.lens.focalMm) < 0.3,
                  QStringLiteral("long shot solved (%1 m, %2 deg, %3 mm)").arg(longPosition).arg(longRotation).arg(raw.lens.focalMm));
        }
    }
    // Projects written before the packed points (number lists) still load.
    {
        QJsonObject old{{QStringLiteral("width"), 960}, {QStringLiteral("height"), 540}, {QStringLiteral("nextId"), 9}};
        QJsonArray oldFrames;
        oldFrames.append(QJsonArray{0.0, QStringLiteral("ab"), 1.0, 0, 3, 10.125, 20.5, 8, 300.001, 2.0});
        oldFrames.append(QJsonArray{1.0, QStringLiteral("cd"), 0.0, 0, 3, 10.5, 21.0});
        old.insert(QStringLiteral("frames"), oldFrames);
        const FeatureTrackCache legacy = FeatureTrackCache::fromJson(old);
        check(legacy.frames.size() == 2 && legacy.frames[0].points.size() == 2 && legacy.frames[0].points[1].id == 8 &&
                  legacy.frames[0].points[1].x == featureGrid(300.001F) && legacy.frames[1].points[0].y == 21.0F &&
                  FeatureTrackCache::fromJson(legacy.toJson()) == legacy,
              "older projects (number lists) load, and save packed without change");
    }
}


int main(int argc, char** argv) {
    QGuiApplication app(argc, argv);
    testGeometry();
    testDataPackage();
    testSolveDolly();
    testSolveIntrinsics();
    testSolveOutliers();
    testSolveNodal();
    testSolveSegments();
    testAlignment();
    testPictureTracking();
    testPictureCutsAndDropouts();
    testMaskExclusion();
    testGraph();
    testBake();
    testOverlay();
    testTrackSource();
    testPerformance();
    return fxtest::finish("camera_tracking_tests");
}
