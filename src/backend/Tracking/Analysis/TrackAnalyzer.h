#pragma once

#include "backend/Tracking/Estimate/GlobalMotionEstimator.h"
#include "backend/Tracking/Model/MotionTrack.h"
#include "backend/Tracking/Model/TrackerParameters.h"

#include <QString>

#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <optional>
#include <vector>

// Where the analysis pictures come from: the luma of one frame of the
// clip's source, addressed like keyframes (timeline-rate frames since the
// source start), at the analysis size. Implementations: LumaFrameReader
// (FFmpeg, stills), synthetic sources in the tests.
class TrackFrameSource {
public:
    virtual ~TrackFrameSource() = default;
    // The picture shown at `frame`; nullopt if it cannot be read.
    virtual std::optional<LumaImage> luma(std::int64_t frame) = 0;
    // The source's own frame shown at `frame` (exact rate mapping). Two
    // timeline frames showing the same source frame have no motion.
    virtual std::int64_t sourceFrameOf(std::int64_t frame) const = 0;
    // Identity of the source content (path, size, modification time, rate):
    // part of every sample key.
    virtual std::uint64_t identity() const = 0;
};

// One analysis run over a clip.
struct TrackJob {
    std::int64_t firstFrame = 0; // inclusive
    std::int64_t lastFrame = 0;  // inclusive
    FrameRate rate;              // the timeline rate (frame grid of the keys)
    TrackAnalysisSettings settings;
    // The analysis region at a frame (it may be animated).
    std::function<TrackRegion(std::int64_t frame)> region;
    // Extra weights at a frame for a w x h picture (the mask port), empty =
    // none, and a hash of what produces them (cache key). Both optional.
    std::function<std::vector<float>(std::int64_t frame, int width, int height)> mask;
    std::function<std::uint64_t(std::int64_t frame)> maskKey;
    std::int64_t referenceFrame = -1; // -1 = firstFrame
    QString sourceName;
    // The cache: samples whose key still matches are reused.
    MotionTrack previous;
};

struct TrackProgress {
    int done = 0;
    int total = 0;
    int computed = 0; // pairs measured in this run
    int reused = 0;   // pairs taken from the cache
};

struct TrackRunResult {
    MotionTrack track; // complete if !cancelled; else what is known so far
    bool cancelled = false;
    int computed = 0;
    int reused = 0;
    std::vector<std::int64_t> computedFrames;
    // Vectors of the measured pairs (viewer preview), by frame.
    std::map<std::int64_t, std::vector<PreviewVector>> preview;
};

// The sample key of `frame`: everything the pair (frame - 1, frame) is
// computed from. Same key = same result.
std::uint64_t trackSampleKey(const TrackJob& job, const TrackFrameSource& source,
                             std::int64_t frame);

// Analyses job.firstFrame .. job.lastFrame synchronously (the worker runs it
// on its thread): reuses every cached sample whose key matches, measures
// the rest pair by pair (each picture is decoded and prepared once), checks
// `cancel` before every frame and reports progress after it. The result is
// resolved (fail-safe applied, motion accumulated from the reference frame)
// with `minimumConfidence`.
TrackRunResult runTrackAnalysis(const TrackJob& job, TrackFrameSource& source,
                                const std::atomic<bool>* cancel,
                                const std::function<void(const TrackProgress&)>& progress,
                                float minimumConfidence = 0.3F);

// The weights of `region` for a w x h picture (1 inside the analysed area,
// 0 elsewhere), multiplied with `mask` if it has w * h entries.
std::vector<float> regionWeights(const TrackRegion& region, int width, int height,
                                 const std::vector<float>& mask = {});
