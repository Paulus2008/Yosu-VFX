#pragma once

#include "CameraTrackData.h"
#include "CameraTrackerParameters.h"
#include "backend/Tracking/Analysis/TrackAnalyzer.h"
#include "backend/Tracking/Estimate/ImagePyramid.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <vector>

// Phase 1 of the Camera Tracker (3D): individual corners on the static
// structure of the shot, followed from frame to frame.
//
//  - Detection: Shi-Tomasi (smallest eigenvalue of the structure tensor),
//    strongest first, at least `minimumDistance` apart, only where the
//    analysis weights allow (the mask excludes moving objects).
//  - Tracking: pyramidal Lucas-Kanade (PyramidalFlow) with a forward-
//    backward check; tracks that do not agree with the epipolar geometry of
//    the frame pair (RANSAC fundamental matrix) are dropped, which removes
//    independent motion the mask missed. Lost tracks are replaced.
//  - Segments: a scene cut, a dark or blurred frame, or too few surviving
//    tracks end the segment hard; nothing is carried over a break, so the
//    solver never mixes two shots. Dark / blurred / featureless frames get
//    no points (the camera there is a gap).
//
// The cache: every frame's key chains its predecessor's key with
// everything the frame is measured from (source identity and frame,
// settings, mask), so the valid cache is exactly the matching prefix: a
// changed frame invalidates itself and everything after it (no cache
// poisoning), a cancelled run resumes at the first missing frame.
struct FeatureTrackJob {
    std::int64_t firstFrame = 0; // inclusive
    std::int64_t lastFrame = 0;  // inclusive
    FeatureTrackSettings settings;
    // Mask port weights for a w x h picture (0..1, empty = none) and the
    // hash of what produces them.
    std::function<std::vector<float>(std::int64_t frame, int width, int height)> mask;
    std::function<std::uint64_t(std::int64_t frame)> maskKey;
    FeatureTrackCache previous;
};

// Wall-clock milliseconds per phase of one Analyze (measured, never part
// of a cache key): where the time goes. read = decode + mask + quality +
// pyramid; detect = Shi-Tomasi; flow = Lucas-Kanade incl. round trip;
// epipolar = F-matrix RANSAC; cut = histogram / correlation tests; solve =
// bundle adjustment; align = world alignment.
struct CameraTrackTimings {
    double read = 0.0;
    double detect = 0.0;
    double flow = 0.0;
    double epipolar = 0.0;
    double cut = 0.0;
    double solve = 0.0;
    double align = 0.0;
    double tracking() const { return read + detect + flow + epipolar + cut; }
};

struct FeatureTrackResult {
    FeatureTrackCache cache; // contiguous from firstFrame (a prefix if cancelled)
    bool cancelled = false;
    int computed = 0;
    int reused = 0;
    CameraTrackTimings timings; // solve / align stay 0 here
};

// The chained key of `frame` after a frame with key `previousKey` (0 for
// the first frame of the job).
std::uint64_t featureFrameKey(std::uint64_t previousKey, const FeatureTrackJob& job, const TrackFrameSource& source,
                              std::int64_t frame);

FeatureTrackResult runFeatureTracking(const FeatureTrackJob& job, TrackFrameSource& source,
                                      const std::atomic<bool>* cancel,
                                      const std::function<void(const TrackProgress&)>& progress);

// Building blocks (tests):
// Up to `count` new corners (x, y) not closer than `minimumDistance` to
// each other or to `existing`, where `weights` (w * h or empty) >= 0.5.
std::vector<std::pair<float, float>> detectFeatures(const ImagePyramid& pyramid, const std::vector<float>& weights,
                                                    const std::vector<FeatureObservation>& existing, int count,
                                                    int minimumDistance, int margin);
// Analysis weights from the mask port: mask itself (inside) or 1 - mask.
std::vector<float> featureWeights(const std::vector<float>& mask, bool inside);
