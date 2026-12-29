#pragma once

#include "MotionMatrix.h"
#include "backend/Time/RationalTime.h"

#include <QJsonObject>
#include <QString>

#include <cstdint>
#include <optional>
#include <vector>

// What the analysis knows about one frame pair (TrackSample::flags).
namespace TrackFlags {
inline constexpr std::uint32_t Measured = 1U << 0;      // the pair was analysed
inline constexpr std::uint32_t SceneCut = 1U << 1;      // a cut between the frames
inline constexpr std::uint32_t LowConfidence = 1U << 2; // below the minimum (resolve)
inline constexpr std::uint32_t Interpolated = 1U << 3;  // motion filled in (resolve)
inline constexpr std::uint32_t Duplicate = 1U << 4;     // same source frame as before
inline constexpr std::uint32_t Dark = 1U << 5;          // too dark to measure
inline constexpr std::uint32_t Blurred = 1U << 6;       // motion blur / no detail
inline constexpr std::uint32_t FewVectors = 1U << 7;    // too few valid vectors
inline constexpr std::uint32_t FitFailed = 1U << 8;     // no model fit the vectors
inline constexpr std::uint32_t First = 1U << 9;         // first frame of the range
// Flags that only resolve() sets (cleared before it runs).
inline constexpr std::uint32_t Resolved = LowConfidence | Interpolated;
} // namespace TrackFlags

// One frame of a track. `frame` is exact: a whole frame of the timeline rate
// counted from the start of the clip's source (EffectContext::sourceFrame),
// the time base of keyframes, so a track stays on the picture when the clip
// is trimmed or split. `delta` is the measured global motion from frame - 1
// to this frame (motion space, MotionMatrix.h): a point at p in frame - 1 is
// at delta(p) here. `key` identifies the inputs the pair was computed from
// (source, analysis settings, region and mask at both frames); a sample whose
// key still matches is reused instead of analysed again.
struct TrackSample {
    std::int64_t frame = 0;
    MotionMatrix delta;
    float confidence = 0.0F;
    std::uint32_t flags = 0;
    std::uint64_t key = 0;
    // Statistics of the measurement (status, tests); not saved.
    int vectors = 0;
    int inliers = 0;

    // After resolve(): the delta that is applied (measured, held or
    // interpolated) and the motion from the reference frame to this frame.
    MotionMatrix applied;
    MotionMatrix absolute;

    bool has(std::uint32_t flag) const noexcept { return (flags & flag) != 0; }
    bool operator==(const TrackSample& other) const {
        return frame == other.frame && delta == other.delta && confidence == other.confidence &&
               (flags & ~TrackFlags::Resolved) == (other.flags & ~TrackFlags::Resolved) &&
               key == other.key;
    }
};

// The global motion of a clip as the tracker measured it: one sample per
// frame of the analysed range, sorted and contiguous, on the timeline rate
// `rate`. Plain data, stored in the tracker node of the project
// (EffectInstance::track) as the analysis cache.
class MotionTrack final {
public:
    FrameRate rate;
    MotionModel model = MotionModel::TRS;
    // The frame where the motion is the identity (absolute = I).
    std::int64_t referenceFrame = 0;
    // Width / height of the analysed picture (auto-crop, viewer preview).
    double aspect = 16.0 / 9.0;
    // The analysed source (for the status line; the keys carry its identity).
    QString source;
    std::vector<TrackSample> samples;

    bool isEmpty() const noexcept { return samples.empty(); }
    std::int64_t firstFrame() const noexcept { return samples.empty() ? 0 : samples.front().frame; }
    std::int64_t lastFrame() const noexcept { return samples.empty() ? -1 : samples.back().frame; }
    const TrackSample* at(std::int64_t frame) const;
    TrackSample* at(std::int64_t frame);

    // The fail-safe: pairs below `minimumConfidence`, without a measurement
    // or across a scene cut are not trusted. A cut holds (identity: the new
    // shot continues where the old one ended, no jump); other gaps take the
    // motion interpolated between the trusted neighbours (or hold at the
    // ends). Then the motion is accumulated from the reference frame in
    // both directions. Sets `applied`, `absolute` and the Resolved flags.
    void resolve(float minimumConfidence);
    // Motion from the reference frame to `frame` (held outside the range).
    MotionMatrix absoluteAt(std::int64_t frame) const;

    // Samples moved to another timeline rate (nearest frame; a frame that
    // receives two keeps the later one). Their keys include the rate, so
    // the next analysis measures them again.
    void rescale(const FrameRate& from, const FrameRate& to);

    QJsonObject toJson() const;
    static MotionTrack fromJson(const QJsonObject& object);

    bool operator==(const MotionTrack& other) const {
        return rate == other.rate && model == other.model &&
               referenceFrame == other.referenceFrame && aspect == other.aspect &&
               source == other.source &&
               samples == other.samples;
    }
    bool operator!=(const MotionTrack& other) const { return !(*this == other); }
};
