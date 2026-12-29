#pragma once

#include "backend/Effects/Stack/EffectStack.h"
#include "backend/Tracking/Model/MotionTrack.h"
#include "backend/Tracking/Model/TrackerParameters.h"

#include <QString>

#include <array>
#include <cstdint>
#include <vector>

// A place in the clip the analysis wants the editor to look at, on the
// keyframe grid (timeline-rate frames since the source start).
struct TrackMarker {
    enum class Kind { LowConfidence, SceneCut };
    std::int64_t frame = 0;
    std::int64_t frames = 1; // length of the range
    Kind kind = Kind::LowConfidence;
    QString label;

    bool operator==(const TrackMarker& other) const {
        return frame == other.frame && frames == other.frames && kind == other.kind &&
               label == other.label;
    }
};

// The tracker's output per frame, as the keys will animate it: the resolved
// motion (fail-safe applied), restricted to the model, rotation unwrapped,
// smoothed within each shot (cuts are never smoothed across) and, for
// "jitter only", divided by its smoothed camera path.
struct TrackCurves {
    std::vector<std::int64_t> frames;
    // MotionParameters order, then the confidence.
    std::array<std::vector<double>, MotionParameters::Count + 1> channels;
    std::vector<MotionMatrix> output; // the matrix of each frame

    std::size_t size() const noexcept { return frames.size(); }
};

namespace TrackKeyWriter {

TrackCurves curves(const MotionTrack& track, const TrackKeySettings& settings);

// Ramer-Douglas-Peucker on one curve: the fewest keys whose linear
// interpolation stays within `tolerance` of every value. The first and last
// frame are always keys. Returns the indices of the kept frames.
std::vector<std::size_t> reduce(const std::vector<std::int64_t>& frames,
                                const std::vector<double>& values, double tolerance);

// Writes the curves as keyframes onto the result values of a tracker node
// (TrackerValues::FirstMotion .. Confidence): previous keys of those values
// are replaced, a channel that does not move becomes a static value. The
// key count stays small (reduce), so the timeline does not get a key per
// frame with every small jump. Returns the number of keys written.
int writeKeys(EffectInstance* tracker, const TrackCurves& curves, const TrackKeySettings& settings);

// Ranges of low confidence (merged) and scene cuts.
std::vector<TrackMarker> markers(const MotionTrack& track);

// The zoom (>= 1) a Crop edge needs so no frame shows outside the picture,
// for a picture of `aspect` (width / height) moved by the tracker output
// (`stabilize`: its inverse, as a stabilising Transform applies it).
double requiredCropZoom(const TrackCurves& curves, double aspect, bool stabilize);

} // namespace TrackKeyWriter
