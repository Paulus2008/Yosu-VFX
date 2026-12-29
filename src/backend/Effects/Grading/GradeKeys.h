#pragma once

#include "backend/Animation/KeyframeTrack.h"

#include <QJsonArray>

#include <functional>
#include <vector>

// The tools of a grade stage that have keys. The window keeps its keys with
// its shape (GradeWindow); the others have GradeKeys, in this order.
enum class GradePart : int { Correction, Curves, Lut, Qualifier, Window };
inline constexpr int GradeKeyedParts = 4;

// The keys of one tool: a key holds all of its numbers. Between two keys every
// number runs as in a KeyframeTrack; what the numbers mean is known to
// GradeStage. Sorted by frame (source frames, as EffectContext::sourceFrame).
class GradeKeys final {
public:
    struct Key {
        std::int64_t frame = 0;
        KeyframeInterpolation interpolation = KeyframeInterpolation::Bezier; // to the next one
        std::vector<float> values;
        bool operator==(const Key& o) const { return frame == o.frame && interpolation == o.interpolation && values == o.values; }
    };
    // Up to four keys around a frame: it lies between `keys[at]` and the next.
    struct Span {
        const Key* keys = nullptr;
        std::size_t count = 0;
        std::size_t at = 0;
        // Number `index` at `frame`; `circle`: 0 and 1 are the same (hue).
        float value(std::size_t index, std::int64_t frame, bool circle = false) const;
    };

    bool isEmpty() const noexcept { return keys_.empty(); }
    const std::vector<Key>& keys() const noexcept { return keys_; }
    const Key* at(std::int64_t frame) const;
    // The one key that holds at `frame`, or the two it lies between.
    const Key* holding(std::int64_t frame) const;
    Span around(std::int64_t frame) const;

    // A new key runs on like the one before it.
    void set(std::int64_t frame, std::vector<float> values);
    bool remove(std::int64_t frame);
    void setInterpolation(std::int64_t frame, KeyframeInterpolation interpolation);
    // The frames change as those of a KeyframeTrack would.
    void moved(const std::function<void(KeyframeTrack&)>& change);

    // [[frame, "bezier", [numbers]], ...]
    QJsonArray toJson() const;
    static GradeKeys fromJson(const QJsonArray& array);

    bool operator==(const GradeKeys& o) const { return keys_ == o.keys_; }

private:
    std::vector<Key> keys_;
};
