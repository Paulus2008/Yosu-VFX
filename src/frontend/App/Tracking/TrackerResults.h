#pragma once

#include "App/Timeline/TimelineModel.h"
#include "backend/Effects/Stack/EffectStack.h"
#include "backend/FrameAnalysis/FootageMask.h"
#include "backend/Tracking/Analysis/LumaFrameReader.h"
#include "backend/Tracking/Analysis/TrackAnalyzer.h"
#include "backend/Tracking/Model/MotionTrack.h"

#include <QHash>
#include <QString>

#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

// What the tracker's analysis does to a clip, without widgets: the job for a
// tracker node of a clip, writing a measured track into the node graph
// (keys, cache, auto-crop of its consumers) and its markers into the clip.
// The Effects page, MainWindow and the tests use the same functions.
namespace TrackerResults {

inline const QString TrackerId = QStringLiteral("transform.tracker");

bool isTracker(const EffectInstance& node);

// The analysis job of tracker node `nodeId` over the whole clip (its source
// frames in the timeline rate): settings, region (animated) and Analysis
// Mask from the node's current values and graph; its cached track.
// `footage`: what a mask that reads pictures gets (FootageMask).
// False if the node is not a tracker of `stack`.
bool buildJob(const EffectStack& stack, int nodeId, const TimelineClip& clip,
              const FrameRate& timelineRate, const FootageMask::Footage& footage, TrackJob* job);

// The reader of the footage a tracker node (2D or 3D) analyses: what feeds
// its Source input (TrackSource). Media In = the clip's own file; a Media
// node = its file with the timebase from `media` (TimelineWidget::
// mediaTimebases) and its Time Offset. False with `reason` when there is
// nothing to read: a generator, the Media In of a Composition clip, media
// that is not in the bin. `analysisHeight` is left to the caller.
bool footageReader(const EffectStack& stack, int nodeId, const TimelineClip& clip, const FrameRate& timelineRate,
                   FrameRateConversion conversion, const QHash<QString, MediaTimebase>& media,
                   LumaFrameReader::Options* options, QString* reason);

// The source the analysis worker reads (on its thread): the reader of
// `options`, decoding one frame ahead of the analysis
// (PrefetchFrameSource). Null with `error` if the file cannot be opened.
std::unique_ptr<TrackFrameSource> openFootage(const LumaFrameReader::Options& options, QString* error);

struct Applied {
    bool ok = false;
    int keys = 0;       // keyframes written
    int lowConfidence = 0; // frames below the minimum confidence
    int sceneCuts = 0;
    std::vector<ClipMarker> markers; // the node's markers (owner = node id)
    double cropZoom = 1.0;           // what a stabilising Crop consumer needs
};

// Stores `track` in tracker `nodeId` of `stack` (the cache) and, unless
// `cacheOnly` (a cancelled run), resolves it with the node's minimum
// confidence and writes its keys; consumers that stabilise with a Crop edge
// get the zoom that hides every edge. Markers follow the node's Markers
// switch.
Applied apply(EffectStack* stack, int nodeId, MotionTrack track, bool cacheOnly = false);
// The keys again from the cached track (key settings changed: smoothing,
// tolerance, output, minimum confidence): no new analysis.
Applied reapply(EffectStack* stack, int nodeId);
// Removes the analysis: cache, result keys (back to the identity), markers.
bool clear(EffectStack* stack, int nodeId);

// `existing` without the markers of `nodeId`, plus `markers`.
std::vector<ClipMarker> replaceMarkers(const std::vector<ClipMarker>& existing, int nodeId,
                                       const std::vector<ClipMarker>& markers);

} // namespace TrackerResults
