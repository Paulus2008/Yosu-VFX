#pragma once

#include "CameraTrackData.h"
#include "CameraTrackerParameters.h"
#include "FeatureTracker.h"

#include <QString>
#include <QStringList>

#include <atomic>
#include <functional>

// One run of the Camera Tracker (3D) over a clip: features (cached per
// frame), solve (cached by its key), alignment (cached by its key). Only
// the stages whose inputs changed run again:
//   - mask, analysis settings, source -> from the first changed frame on;
//   - lens / solve settings -> solve + align, no tracking;
//   - alignment -> align only (realign() does it on the GUI thread).
struct CameraTrackJob {
    FeatureTrackJob features;
    CameraSolveSettings solve;
    CameraAlignSettings align;
    FrameRate rate;
    QString sourceName;
    CameraTrackAnalysis previous; // the node's cache
};

struct CameraTrackProgress {
    enum class Stage { Tracking, Solving };
    Stage stage = Stage::Tracking;
    int done = 0;
    int total = 0;
    int computed = 0;
    int reused = 0;
};

struct CameraTrackRunResult {
    CameraTrackAnalysis analysis;
    bool cancelled = false; // features are a prefix, the solve is the previous one
    int computed = 0;       // frames tracked in this run
    int reused = 0;         // frames from the cache
    bool solved = false;    // the solve ran (not taken from the cache)
    CameraTrackTimings timings;
    QStringList notes;
};

// The key of the solve: the features (the last frame's chained key covers
// every frame), the frame range and the solve settings.
std::uint64_t cameraSolveKey(const FeatureTrackCache& features, const CameraSolveSettings& settings);
std::uint64_t cameraAlignKey(std::uint64_t solveKey, const CameraAlignSettings& settings);

CameraTrackRunResult runCameraTrackAnalysis(const CameraTrackJob& job, TrackFrameSource& source,
                                            const std::atomic<bool>* cancel,
                                            const std::function<void(const CameraTrackProgress&)>& progress);

// Moves the raw solve into the world of `settings` if its key changed.
// True if `analysis` changed.
bool realignCameraTrack(CameraTrackAnalysis* analysis, const CameraAlignSettings& settings,
                        QStringList* notes = nullptr);

