#include "CameraTrackAnalyzer.h"

#include "CameraAlignment.h"
#include "CameraSolver.h"
#include "backend/Tracking/Model/TrackerParameters.h"

#include <chrono>

namespace {

double milliseconds(std::chrono::steady_clock::time_point since) {
    return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - since).count();
}

} // namespace

std::uint64_t cameraSolveKey(const FeatureTrackCache& features, const CameraSolveSettings& settings) {
    TrackHash hash;
    hash.add("solve-key/1", 11);
    hash.add(settings.hash()).add(features.width).add(features.height);
    hash.add(static_cast<std::int64_t>(features.frames.size()));
    if (!features.frames.empty()) {
        hash.add(features.frames.front().frame).add(features.frames.back().key);
    }
    return hash.value();
}

std::uint64_t cameraAlignKey(std::uint64_t solveKey, const CameraAlignSettings& settings) {
    TrackHash hash;
    hash.add(solveKey).add(settings.hash());
    return hash.value();
}

bool realignCameraTrack(CameraTrackAnalysis* analysis, const CameraAlignSettings& settings, QStringList* notes) {
    if (!analysis || analysis->raw.isEmpty()) {
        return false;
    }
    const std::uint64_t key = cameraAlignKey(analysis->solveKey, settings);
    if (key == analysis->alignKey && !analysis->solve.isEmpty()) {
        return false;
    }
    analysis->solve = alignCameraTrack(analysis->raw, settings, notes);
    analysis->alignKey = key;
    return true;
}

CameraTrackRunResult runCameraTrackAnalysis(const CameraTrackJob& job, TrackFrameSource& source,
                                            const std::atomic<bool>* cancel,
                                            const std::function<void(const CameraTrackProgress&)>& progress) {
    CameraTrackRunResult result;
    result.analysis = job.previous;
    result.analysis.source = job.sourceName;
    FeatureTrackResult tracked = runFeatureTracking(job.features, source, cancel, [&](const TrackProgress& p) {
        if (progress) {
            progress({CameraTrackProgress::Stage::Tracking, p.done, p.total, p.computed, p.reused});
        }
    });
    result.analysis.features = std::move(tracked.cache);
    result.computed = tracked.computed;
    result.reused = tracked.reused;
    result.timings = tracked.timings;
    if (tracked.cancelled) {
        result.cancelled = true;
        // A solve of other features would be stale (cache poisoning): it
        // only stays if the features it was made from are unchanged.
        if (cameraSolveKey(result.analysis.features, job.solve) != result.analysis.solveKey) {
            result.analysis.raw = {};
            result.analysis.solve = {};
            result.analysis.solveKey = 0;
            result.analysis.alignKey = 0;
        }
        return result;
    }
    const std::uint64_t solveKey = cameraSolveKey(result.analysis.features, job.solve);
    if (solveKey != result.analysis.solveKey || result.analysis.raw.isEmpty()) {
        const int total = static_cast<int>(result.analysis.features.frames.size());
        const auto solveStart = std::chrono::steady_clock::now();
        CameraTrackData raw = solveCameraTrack(result.analysis.features, job.solve, job.rate, cancel,
                                               [&](const CameraSolveProgress& p) {
                                                   if (progress) {
                                                       const int done = p.segments > 0 ? total * p.segment / p.segments : 0;
                                                       progress({CameraTrackProgress::Stage::Solving, done, total,
                                                                 result.computed, result.reused});
                                                   }
                                               });
        result.timings.solve = milliseconds(solveStart);
        if (cancel && cancel->load()) {
            result.cancelled = true;
            result.analysis.raw = {}; // stale: made from other features
            result.analysis.solve = {};
            result.analysis.solveKey = 0;
            result.analysis.alignKey = 0;
            return result;
        }
        result.analysis.raw = std::move(raw);
        result.analysis.solveKey = solveKey;
        result.analysis.alignKey = 0;
        result.solved = true;
    }
    const auto alignStart = std::chrono::steady_clock::now();
    realignCameraTrack(&result.analysis, job.align, &result.notes);
    result.timings.align = milliseconds(alignStart);
    return result;
}
