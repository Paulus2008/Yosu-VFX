#pragma once

#include "backend/Animation/KeyframeTrack.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QString>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <optional>
#include <vector>

// A set of values of an audio track over time (where it sits, how its sound
// field is turned): static values and, per value, keys at timeline frames (of
// the project's frame rate). A value without keys keeps its static value.
//
// T is plain data: Values (their number), Ids (their names in a project),
// values(), fromValues() and clamped().
template<typename T>
class KeyedValues final {
public:
    bool isAnimated() const noexcept;
    // Between frames too: the mix evaluates it at samples. No allocation.
    T at(double timelineFrame) const noexcept;

    // An edit at the playhead. With `autoKey` all values get a key at
    // `frame`. Without, no key is ever added: a value changes in its key at
    // `frame`; if it has none there, everywhere by the same amount, so that a
    // path moves as a whole, as far as all of its keys stay in range.
    void edit(std::int64_t frame, const T& wanted, bool autoKey);
    // Keys all values at `frame` with what they are there.
    void addKey(std::int64_t frame);
    // Without any key left, the values stay as the last key had them.
    void removeKey(std::int64_t frame);
    void clearKeys(std::int64_t frame); // static as they are at `frame`
    // KeyframeTrack::move() and shift() of all values.
    bool moveKey(std::int64_t from, std::int64_t to);
    void shift(std::int64_t from, std::int64_t distance);
    bool hasKey(std::int64_t frame) const;
    std::vector<std::int64_t> keyFrames() const; // sorted, unique
    std::optional<std::int64_t> previousKey(std::int64_t frame) const;
    std::optional<std::int64_t> nextKey(std::int64_t frame) const;
    // The project's frame rate changed: the keys keep their time.
    void rescale(const FrameRate& from, const FrameRate& to);

    QJsonObject toJson() const;
    static KeyedValues fromJson(const QJsonObject& object);

    bool operator==(const KeyedValues& other) const {
        return fixed_ == other.fixed_ && keys_ == other.keys_;
    }

private:
    void move(std::size_t index, float distance); // all keys of a value

    T fixed_;
    std::array<KeyframeTrack, T::Values> keys_;
};

template<typename T>
bool KeyedValues<T>::isAnimated() const noexcept {
    return std::any_of(keys_.begin(), keys_.end(),
                       [](const KeyframeTrack& track) { return !track.isEmpty(); });
}

template<typename T>
T KeyedValues<T>::at(double timelineFrame) const noexcept {
    std::array<float, T::Values> values = fixed_.values();
    for (std::size_t index = 0; index < values.size(); ++index) {
        if (!keys_[index].isEmpty()) {
            values[index] = keys_[index].sample(timelineFrame);
        }
    }
    // Bézier segments may leave the range between two keys.
    return T::fromValues(values).clamped();
}

template<typename T>
void KeyedValues<T>::edit(std::int64_t frame, const T& wanted, bool autoKey) {
    const auto values = wanted.clamped().values();
    if (autoKey) {
        for (std::size_t index = 0; index < values.size(); ++index) {
            keys_[index].set(frame, values[index]);
        }
        return;
    }
    const auto current = at(static_cast<double>(frame)).values();
    auto fixed = fixed_.values();
    for (std::size_t index = 0; index < values.size(); ++index) {
        if (keys_[index].isEmpty()) {
            fixed[index] = values[index];
        } else if (keys_[index].at(frame)) {
            keys_[index].set(frame, values[index]);
        } else if (values[index] != current[index]) {
            move(index, values[index] - current[index]);
        }
    }
    fixed_ = T::fromValues(fixed);
}

template<typename T>
void KeyedValues<T>::move(std::size_t index, float distance) {
    std::vector<Keyframe> keys = keys_[index].keys();
    for (const Keyframe& key : keys) {
        auto values = fixed_.values();
        values[index] = key.value + distance;
        const float possible = T::fromValues(values).clamped().values()[index] - key.value;
        distance = std::abs(possible) < std::abs(distance) ? possible : distance;
    }
    for (Keyframe& key : keys) {
        key.value += distance;
        keys_[index].set(key);
    }
}

template<typename T>
void KeyedValues<T>::addKey(std::int64_t frame) {
    edit(frame, at(static_cast<double>(frame)), true);
}

template<typename T>
void KeyedValues<T>::removeKey(std::int64_t frame) {
    const T here = at(static_cast<double>(frame));
    for (KeyframeTrack& track : keys_) {
        track.remove(frame);
    }
    if (!isAnimated()) {
        fixed_ = here;
    }
}

template<typename T>
void KeyedValues<T>::clearKeys(std::int64_t frame) {
    fixed_ = at(static_cast<double>(frame));
    keys_ = {};
}

template<typename T>
bool KeyedValues<T>::moveKey(std::int64_t from, std::int64_t to) {
    bool moved = false;
    for (KeyframeTrack& track : keys_) {
        moved = track.move(from, to) || moved;
    }
    return moved;
}

template<typename T>
void KeyedValues<T>::shift(std::int64_t from, std::int64_t distance) {
    // A value whose last key was cut out stays where it was.
    const auto here = at(static_cast<double>(from)).values();
    auto fixed = fixed_.values();
    for (std::size_t index = 0; index < fixed.size(); ++index) {
        if (!keys_[index].isEmpty()) {
            keys_[index].shift(from, distance);
            fixed[index] = keys_[index].isEmpty() ? here[index] : fixed[index];
        }
    }
    fixed_ = T::fromValues(fixed);
}

template<typename T>
bool KeyedValues<T>::hasKey(std::int64_t frame) const {
    return std::any_of(keys_.begin(), keys_.end(),
                       [frame](const KeyframeTrack& track) { return track.at(frame) != nullptr; });
}

template<typename T>
std::vector<std::int64_t> KeyedValues<T>::keyFrames() const {
    std::vector<std::int64_t> frames;
    for (const KeyframeTrack& track : keys_) {
        for (const Keyframe& key : track.keys()) {
            frames.push_back(key.frame);
        }
    }
    std::sort(frames.begin(), frames.end());
    frames.erase(std::unique(frames.begin(), frames.end()), frames.end());
    return frames;
}

template<typename T>
std::optional<std::int64_t> KeyedValues<T>::previousKey(std::int64_t frame) const {
    std::optional<std::int64_t> best;
    for (const KeyframeTrack& track : keys_) {
        const auto candidate = track.previous(frame);
        if (candidate && (!best || *candidate > *best)) {
            best = candidate;
        }
    }
    return best;
}

template<typename T>
std::optional<std::int64_t> KeyedValues<T>::nextKey(std::int64_t frame) const {
    std::optional<std::int64_t> best;
    for (const KeyframeTrack& track : keys_) {
        const auto candidate = track.next(frame);
        if (candidate && (!best || *candidate < *best)) {
            best = candidate;
        }
    }
    return best;
}

template<typename T>
void KeyedValues<T>::rescale(const FrameRate& from, const FrameRate& to) {
    for (KeyframeTrack& track : keys_) {
        track.rescale(from, to);
    }
}

template<typename T>
QJsonObject KeyedValues<T>::toJson() const {
    QJsonObject object;
    QJsonObject keys;
    const auto values = fixed_.values();
    for (std::size_t index = 0; index < values.size(); ++index) {
        const QString id = QString::fromLatin1(T::Ids[index]);
        object.insert(id, static_cast<double>(values[index]));
        if (!keys_[index].isEmpty()) {
            keys.insert(id, keys_[index].toJson());
        }
    }
    if (!keys.isEmpty()) {
        object.insert(QStringLiteral("keys"), keys);
    }
    return object;
}

template<typename T>
KeyedValues<T> KeyedValues<T>::fromJson(const QJsonObject& object) {
    KeyedValues track;
    auto values = track.fixed_.values();
    const QJsonObject keys = object.value(QStringLiteral("keys")).toObject();
    for (std::size_t index = 0; index < values.size(); ++index) {
        const QString id = QString::fromLatin1(T::Ids[index]);
        values[index] = static_cast<float>(object.value(id).toDouble(values[index]));
        track.keys_[index] = KeyframeTrack::fromJson(keys.value(id).toArray());
    }
    track.fixed_ = T::fromValues(values).clamped();
    return track;
}
