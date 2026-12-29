#pragma once

#include "CameraGeometry.h"
#include "CameraTrackData.h"
#include "CameraTrackerParameters.h"

#include <atomic>
#include <functional>
#include <vector>

// Phase 2 and 3 of the Camera Tracker (3D): the camera of every frame from
// the feature tracks, one segment at a time (segments never share points
// or cameras).
//
//  1. Keyframes: a new one whenever the median parallax since the last one
//     reaches the keyframe spacing or too many tracks were lost.
//  2. Initialisation: the essential matrix (RANSAC, 8-point) of the first
//     keyframe and the first later one with enough triangulation angle;
//     its points are triangulated. Where a plane explains the pair, the two
//     cameras of its homography are solved to the end, and the fit decides.
//     A segment without parallax (a nodal
//     pan, a tripod) is solved as pure rotation instead.
//  3. Growth: every further keyframe is resected (RANSAC DLT, then robust
//     Gauss-Newton) and new tracks are triangulated; every few keyframes a
//     bundle adjustment keeps the drift down.
//  4. Global bundle adjustment per segment (Levenberg-Marquardt, Huber,
//     Schur complement on the points): all keyframe poses and points, and
//     if asked the focal length and the lens distortion (k1, k2, p1, p2).
//     Then the outliers (reprojection error above the threshold) are
//     removed and it runs again.
//  5. Every frame: its pose from the solved points (robust resection
//     starting at the neighbour's pose), its reprojection error,
//     confidence and status. Frames that fail are gaps.
//
// The result is in the solver's own frame per segment (the first keyframe
// at the origin, baseline 1); CameraAlignment moves it into the world.
struct CameraSolveProgress {
    int segment = 0;
    int segments = 0;
};

CameraTrackData solveCameraTrack(const FeatureTrackCache& features, const CameraSolveSettings& settings,
                                 const FrameRate& rate, const std::atomic<bool>* cancel = nullptr,
                                 const std::function<void(const CameraSolveProgress&)>& progress = {});

// Building blocks (tests and the overlay).
namespace CameraSolver {

using CameraGeometry::Intrinsics;
using CameraGeometry::Pose;
using CameraGeometry::V3;

// Which intrinsics a bundle adjustment refines.
struct FreeIntrinsics {
    bool focal = false;
    bool k1 = false;
    bool k2 = false;
    bool tangential = false; // p1, p2
    int count() const { return (focal ? 1 : 0) + (k1 ? 1 : 0) + (k2 ? 1 : 0) + (tangential ? 2 : 0); }
};

struct Observation {
    int camera = 0;
    int point = 0;
    double u = 0.0; // pixels
    double v = 0.0;
};

struct BundleProblem {
    std::vector<Pose> cameras;
    std::vector<char> fixed; // per camera: not refined (the gauge)
    std::vector<V3> points;
    std::vector<Observation> observations;
    Intrinsics intrinsics;
    double pixelAspect = 1.0; // fy / fx, kept while fx is refined
    FreeIntrinsics free;
    double huber = 2.0; // px
    // Rotation only (nodal): translations stay, points are directions.
    bool rotationOnly = false;
};

struct BundleReport {
    int iterations = 0;
    double initialRms = 0.0;
    double finalRms = 0.0;
};

// Levenberg-Marquardt with the Schur complement: the point blocks (3 x 3)
// are eliminated, the reduced camera system (6 per free camera plus the
// free intrinsics) is solved densely by Cholesky.
BundleReport bundleAdjust(BundleProblem* problem, int maximumIterations);

// Robust (Huber) Gauss-Newton of one pose against fixed points. Returns
// the RMS error (px) of the inliers below `threshold`, their count in
// *inliers; the pose is only changed if it improved.
double refinePose(Pose* pose, const std::vector<V3>& points, const std::vector<std::pair<double, double>>& pixels,
                  const Intrinsics& intrinsics, double threshold, int* inliers);

// Reprojection error (px) of one observation; negative behind the camera.
double reprojectionError(const Pose& pose, const V3& point, const Intrinsics& intrinsics, double u, double v);

} // namespace CameraSolver
