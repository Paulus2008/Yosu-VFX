#pragma once

#include "backend/Animation/KeyframeTrack.h"

#include <QJsonArray>

#include <cstdint>
#include <functional>
#include <optional>
#include <vector>

// The animated floats of one node: value index (EffectInstance::values,
// Color = 3 floats) -> its keys. Floats without keys keep their static value.
class EffectAnimation final {
public:
    bool isEmpty() const noexcept { return tracks_.empty(); }
    bool isAnimated(int valueIndex) const;
    const KeyframeTrack* track(int valueIndex) const;

    void setKey(int valueIndex, std::int64_t frame, float value);
    // Removes the key; a track without keys is dropped.
    bool removeKey(int valueIndex, std::int64_t frame);
    void clear(int valueIndex);
    // Replaces the keys of `valueIndex` (an empty track: not animated).
    void setTrack(int valueIndex, KeyframeTrack track);
    bool hasKey(int valueIndex, std::int64_t frame) const;
    // `values` with every animated float evaluated at `frame`.
    std::vector<float> apply(std::vector<float> values, std::int64_t frame) const;
    // Every frame with a key on any track (sorted, unique).
    std::vector<std::int64_t> keyFrames() const;
    void rescale(const FrameRate& from, const FrameRate& to);
    // Every key to where `place` puts its frame (a clip that was retimed); one
    // that runs backwards turns its curves round.
    void moveKeys(const std::function<std::int64_t(std::int64_t)>& place);

    // [{"value": index, "keys": [...]}, ...]
    QJsonArray toJson() const;
    static EffectAnimation fromJson(const QJsonArray& array);

    bool operator==(const EffectAnimation& other) const { return tracks_ == other.tracks_; }
    bool operator!=(const EffectAnimation& other) const { return !(*this == other); }

private:
    struct Entry {
        int valueIndex = 0;
        KeyframeTrack track;
        bool operator==(const Entry& other) const {
            return valueIndex == other.valueIndex && track == other.track;
        }
    };
    Entry* find(int valueIndex);
    const Entry* find(int valueIndex) const;

    std::vector<Entry> tracks_; // sorted by valueIndex
};

// What an edit of one animated or static value did (EffectInstance::editValue).
enum class KeyedEdit {
    Static,     // not animated: the static value changed
    UpdatedKey, // the key at this frame got the value
    AddedKey,   // animated, no key here, auto-key on: a key was added
    Rejected    // animated, no key here, auto-key off: nothing changed
};
