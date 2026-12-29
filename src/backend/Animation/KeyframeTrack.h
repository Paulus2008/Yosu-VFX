#pragma once

#include "backend/Time/RationalTime.h"

#include <QJsonArray>
#include <QString>

#include <cstdint>
#include <functional>
#include <optional>
#include <vector>

// How a key blends into the next one. Linear and Hold (step) are the basics,
// EaseInOut a smoothstep between two keys, Bezier a cubic through the
// tangents of both keys (unknown ids load as Linear).
enum class KeyframeInterpolation { Linear, Hold, EaseInOut, Bezier };

// Where the tangents of a key come from (used by Bezier segments):
//   Auto     smooth through the neighbours, flat at peaks (no overshoot)
//   Linear   towards the neighbouring keys
//   Flat     horizontal
//   Aligned  set by hand, one line through the key
//   Broken   set by hand, in and out apart
enum class KeyframeTangents { Auto, Linear, Flat, Aligned, Broken };

QString keyframeInterpolationId(KeyframeInterpolation interpolation);
KeyframeInterpolation keyframeInterpolationFromId(const QString& id);
QString keyframeTangentsId(KeyframeTangents tangents);
KeyframeTangents keyframeTangentsFromId(const QString& id);

// One key of an animated parameter. `frame` is exact: a whole frame of the
// timeline rate (FrameRate {num, den}). Its origin belongs to the owner:
// effects count from the start of the clip's source (EffectAnimation), so
// keys stay on the picture when the clip is trimmed or split; audio tracks
// count timeline frames (SpatialTrack). No milliseconds, no doubles.
struct Keyframe {
    std::int64_t frame = 0;
    float value = 0.0F;
    // From this key to the next one.
    KeyframeInterpolation interpolation = KeyframeInterpolation::Linear;
    // Bezier: slopes in value per frame; stored for Aligned and Broken only.
    // The handles reach a third of the way to the neighbouring key, so the
    // segment is a cubic in time and needs no root search.
    KeyframeTangents tangents = KeyframeTangents::Auto;
    float inSlope = 0.0F;
    float outSlope = 0.0F;

    bool operator==(const Keyframe& other) const {
        return frame == other.frame && value == other.value &&
               interpolation == other.interpolation && tangents == other.tangents &&
               inSlope == other.inSlope && outSlope == other.outSlope;
    }
};

// The keys of one float (sorted by frame, one key per frame).
// Before the first key the first value holds, after the last the last.
class KeyframeTrack final {
public:
    bool isEmpty() const noexcept { return keys_.empty(); }
    const std::vector<Keyframe>& keys() const noexcept { return keys_; }

    // Adds or replaces the key at `frame` (a replaced key keeps its mode
    // unless one is given).
    void set(std::int64_t frame, float value,
             std::optional<KeyframeInterpolation> interpolation = std::nullopt);
    // Adds or replaces the key at key.frame with everything it holds.
    void set(const Keyframe& key);
    bool remove(std::int64_t frame);
    // The key at `from` goes to `to` with everything it holds and replaces a
    // key there. False: no key at `from`.
    bool move(std::int64_t from, std::int64_t to);
    // Time was put in or cut out: the keys from `from` on move by `distance`.
    // Backward, those in the time that is cut out (`distance` before) go.
    void shift(std::int64_t from, std::int64_t distance);
    const Keyframe* at(std::int64_t frame) const;
    float valueAt(std::int64_t frame) const { return sample(static_cast<double>(frame)); }
    // Between frames (the curve editor draws with it).
    float sample(double frame) const;
    // The same for keys that lie elsewhere: between keys[index] and the next.
    static float sampleSegment(const Keyframe* keys, std::size_t count, std::size_t index, double frame);
    // The slopes key `index` really has (its tangents evaluated).
    struct Slopes {
        double in = 0.0;
        double out = 0.0;
    };
    Slopes slopesOf(std::size_t index) const { return slopesOf(keys_.data(), keys_.size(), index); }
    static Slopes slopesOf(const Keyframe* keys, std::size_t count, std::size_t index);
    // Nearest key strictly before / after `frame`.
    std::optional<std::int64_t> previous(std::int64_t frame) const;
    std::optional<std::int64_t> next(std::int64_t frame) const;
    // Keys moved to another timeline rate (nearest frame, as clip positions).
    // Keys that land on the same frame keep the later one.
    void rescale(const FrameRate& from, const FrameRate& to);

    // Every key to where `place` (monotone) puts its frame. If it runs
    // backwards, a segment keeps its shape seen from the other side.
    void place(const std::function<std::int64_t(std::int64_t)>& place);

    // [[frame, value, "linear"], ...]; keys with other tangents than Auto
    // append [.., tangents id, in slope, out slope]
    QJsonArray toJson() const;
    static KeyframeTrack fromJson(const QJsonArray& array);

    bool operator==(const KeyframeTrack& other) const { return keys_ == other.keys_; }
    bool operator!=(const KeyframeTrack& other) const { return !(*this == other); }

private:
    std::vector<Keyframe> keys_;
};
