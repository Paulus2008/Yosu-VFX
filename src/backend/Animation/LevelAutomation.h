#pragma once

#include "KeyframeTrack.h"

#include <QJsonObject>

#include <cstdint>
#include <utility>
#include <vector>

// A level in dB over time: a static value, or keys at timeline frames (of the
// project's frame rate). At or below MinimumDb it is off (-inf). A fader starts
// at 0 dB, a send (the default) off, each with its own maximum.
class LevelAutomation final {
public:
    static constexpr float MinimumDb = -60.0F;
    static constexpr float MaximumDb = 10.0F; // of a send

    LevelAutomation() noexcept : LevelAutomation(MinimumDb, MaximumDb) {}
    LevelAutomation(float valueDb, float maximumDb, KeyframeTrack keys = {}) noexcept
        : value_(valueDb), maximum_(maximumDb), keys_(std::move(keys)) {}

    bool isAnimated() const noexcept { return !keys_.isEmpty(); }
    // Never makes a sound: no value above MinimumDb.
    bool isOff() const noexcept;
    // Between frames too: the mix evaluates it at samples. No allocation.
    float at(double timelineFrame) const noexcept;

    // The static value; once there are keys, the key at `frame` (added).
    void edit(std::int64_t frame, float valueDb);
    bool hasKey(std::int64_t frame) const { return keys_.at(frame) != nullptr; }
    const std::vector<Keyframe>& keys() const noexcept { return keys_.keys(); }
    // Without any key left, the value stays what it was at `frame`.
    void toggleKey(std::int64_t frame);
    // KeyframeTrack::move() and shift().
    bool moveKey(std::int64_t from, std::int64_t to) { return keys_.move(from, to); }
    void shift(std::int64_t from, std::int64_t distance);
    // The project's frame rate changed: the keys keep their time.
    void rescale(const FrameRate& from, const FrameRate& to) { keys_.rescale(from, to); }

    QJsonObject toJson() const;
    // `blank`: value and maximum of a new one.
    static LevelAutomation fromJson(const QJsonObject& object, LevelAutomation blank);

    bool operator==(const LevelAutomation& other) const {
        return value_ == other.value_ && keys_ == other.keys_;
    }

private:
    float value_;
    float maximum_;
    KeyframeTrack keys_;
};
