#pragma once

#include "TrackAnalyzer.h"
#include "backend/Tracking/Model/PlanarParameters.h"

#include <atomic>
#include <cstdint>
#include <functional>
#include <vector>

// One run of the Planar Tracker over a clip: the surface between `corners` at
// frame `reference`, followed from there to both ends.
struct PlanarJob {
    std::int64_t firstFrame = 0; // inclusive
    std::int64_t lastFrame = 0;  // inclusive
    std::int64_t reference = 0;
    Corners corners = CornerGeometry::WholePicture;
    PlanarSettings settings;
    // How covered each pixel of a w x h picture is (the Occluder Mask port;
    // 1 = covered). Empty: nothing.
    std::function<std::vector<float>(std::int64_t frame, int width, int height)> occluder;
};

struct PlanarFrame {
    std::int64_t frame = 0;
    Corners corners{};
    MotionMatrix motion; // reference -> this frame, motion space
    float confidence = 0.0F;
    // False: not followed here, put between the nearest frames that were.
    bool followed = false;
};

struct PlanarRunResult {
    std::vector<PlanarFrame> frames; // by frame, contiguous around the reference
    std::int64_t reference = 0;
    double aspect = 16.0 / 9.0;
    int lost = 0; // frames not followed
    bool cancelled = false;
};

// Follows the surface synchronously (AnalysisWorker runs it on its thread):
// from the last good frame to the next one (planarFlow), then against the
// reference frame itself or, without it, against that last good frame
// (PlanarTemplate). Against the reference no error adds up, and a surface that
// was covered is found again. Backwards the pictures are read forward in
// blocks: a file with long GOPs would decode each of them many times.
PlanarRunResult runPlanarAnalysis(const PlanarJob& job, TrackFrameSource& source, const std::atomic<bool>* cancel,
                                  const std::function<void(const TrackProgress&)>& progress);
