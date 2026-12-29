#include "KeyframeTrack.h"

#include <QJsonValue>

#include <algorithm>
#include <cmath>
#include <utility>

QString keyframeInterpolationId(KeyframeInterpolation interpolation) {
    switch (interpolation) {
    case KeyframeInterpolation::Hold:
        return QStringLiteral("hold");
    case KeyframeInterpolation::EaseInOut:
        return QStringLiteral("ease");
    case KeyframeInterpolation::Bezier:
        return QStringLiteral("bezier");
    case KeyframeInterpolation::Linear:
        break;
    }
    return QStringLiteral("linear");
}

namespace {

constexpr std::pair<KeyframeTangents, const char*> TangentIds[] = {
    {KeyframeTangents::Auto, "auto"},
    {KeyframeTangents::Linear, "linear"},
    {KeyframeTangents::Flat, "flat"},
    {KeyframeTangents::Aligned, "aligned"},
    {KeyframeTangents::Broken, "broken"}};

} // namespace

QString keyframeTangentsId(KeyframeTangents tangents) {
    for (const auto& [value, id] : TangentIds) {
        if (value == tangents) {
            return QString::fromLatin1(id);
        }
    }
    return QStringLiteral("auto");
}

KeyframeTangents keyframeTangentsFromId(const QString& id) {
    for (const auto& [value, name] : TangentIds) {
        if (id == QLatin1String(name)) {
            return value;
        }
    }
    return KeyframeTangents::Auto;
}

KeyframeInterpolation keyframeInterpolationFromId(const QString& id) {
    if (id == QLatin1String("hold")) {
        return KeyframeInterpolation::Hold;
    }
    if (id == QLatin1String("ease")) {
        return KeyframeInterpolation::EaseInOut;
    }
    if (id == QLatin1String("bezier")) {
        return KeyframeInterpolation::Bezier;
    }
    return KeyframeInterpolation::Linear;
}

// --- KeyframeTrack ------------------------------------------------------------

void KeyframeTrack::set(std::int64_t frame, float value,
                        std::optional<KeyframeInterpolation> interpolation) {
    const auto position = std::lower_bound(
        keys_.begin(), keys_.end(), frame,
        [](const Keyframe& key, std::int64_t wanted) { return key.frame < wanted; });
    if (position != keys_.end() && position->frame == frame) {
        position->value = value;
        if (interpolation) {
            position->interpolation = *interpolation;
        }
        return;
    }
    keys_.insert(position,
                 Keyframe{frame, value, interpolation.value_or(KeyframeInterpolation::Linear)});
}

void KeyframeTrack::set(const Keyframe& key) {
    set(key.frame, key.value, key.interpolation);
    *std::find_if(keys_.begin(), keys_.end(),
                  [&key](const Keyframe& entry) { return entry.frame == key.frame; }) = key;
}

KeyframeTrack::Slopes KeyframeTrack::slopesOf(const Keyframe* keys, std::size_t count, std::size_t index) {
    const Keyframe& key = keys[index];
    const auto secant = [](const Keyframe& a, const Keyframe& b) {
        return (static_cast<double>(b.value) - a.value) / static_cast<double>(b.frame - a.frame);
    };
    const bool first = index == 0;
    const bool last = index + 1 == count;
    const double before = first ? 0.0 : secant(keys[index - 1], key);
    const double after = last ? 0.0 : secant(key, keys[index + 1]);
    switch (key.tangents) {
    case KeyframeTangents::Flat:
        return {};
    case KeyframeTangents::Linear:
        return {before, after};
    case KeyframeTangents::Aligned:
        return {key.outSlope, key.outSlope};
    case KeyframeTangents::Broken:
        return {key.inSlope, key.outSlope};
    case KeyframeTangents::Auto:
        break;
    }
    if (first || last || before * after <= 0.0) {
        return {}; // ends and peaks: flat
    }
    // Slope through the neighbours, limited so the segment stays monotone.
    const double slope = (static_cast<double>(keys[index + 1].value) - keys[index - 1].value) /
                         static_cast<double>(keys[index + 1].frame - keys[index - 1].frame);
    const double limit = 3.0 * std::min(std::abs(before), std::abs(after));
    const double limited = std::clamp(slope, -limit, limit);
    return {limited, limited};
}

bool KeyframeTrack::remove(std::int64_t frame) {
    const auto found = std::find_if(keys_.begin(), keys_.end(),
                                    [frame](const Keyframe& key) { return key.frame == frame; });
    if (found == keys_.end()) {
        return false;
    }
    keys_.erase(found);
    return true;
}

bool KeyframeTrack::move(std::int64_t from, std::int64_t to) {
    const Keyframe* found = at(from);
    if (!found) {
        return false;
    }
    if (from != to) {
        Keyframe key = *found;
        remove(from);
        key.frame = to;
        set(key);
    }
    return true;
}

void KeyframeTrack::shift(std::int64_t from, std::int64_t distance) {
    const auto before = [](const Keyframe& key, std::int64_t frame) { return key.frame < frame; };
    if (distance < 0) {
        const auto cut = std::lower_bound(keys_.begin(), keys_.end(), from + distance, before);
        keys_.erase(cut, std::lower_bound(cut, keys_.end(), from, before));
    }
    for (auto key = std::lower_bound(keys_.begin(), keys_.end(), from, before); key != keys_.end(); ++key) {
        key->frame += distance;
    }
}

const Keyframe* KeyframeTrack::at(std::int64_t frame) const {
    const auto found = std::find_if(keys_.begin(), keys_.end(),
                                    [frame](const Keyframe& key) { return key.frame == frame; });
    return found == keys_.end() ? nullptr : &*found;
}

float KeyframeTrack::sample(double frame) const {
    if (keys_.empty()) {
        return 0.0F;
    }
    if (frame <= static_cast<double>(keys_.front().frame)) {
        return keys_.front().value;
    }
    if (frame >= static_cast<double>(keys_.back().frame)) {
        return keys_.back().value;
    }
    // First key after `frame`; the one before it starts the segment.
    const auto after = std::upper_bound(
        keys_.begin(), keys_.end(), frame,
        [](double wanted, const Keyframe& key) { return wanted < static_cast<double>(key.frame); });
    return sampleSegment(keys_.data(), keys_.size(), static_cast<std::size_t>(after - keys_.begin()) - 1, frame);
}

float KeyframeTrack::sampleSegment(const Keyframe* keys, std::size_t count, std::size_t index, double frame) {
    const Keyframe& a = keys[index];
    const Keyframe& b = keys[index + 1];
    if (a.interpolation == KeyframeInterpolation::Hold) {
        return a.value;
    }
    // Exact integer frames; the share is the only fraction.
    const auto length = static_cast<double>(b.frame - a.frame);
    double t = (frame - static_cast<double>(a.frame)) / length;
    if (a.interpolation == KeyframeInterpolation::Bezier) {
        // Handles at a third of the segment: the Hermite form of the cubic.
        const double out = slopesOf(keys, count, index).out * length;
        const double in = slopesOf(keys, count, index + 1).in * length;
        const double rest = 1.0 - t;
        return static_cast<float>(rest * rest * (1.0 + 2.0 * t) * a.value +
                                  t * rest * rest * out + t * t * (3.0 - 2.0 * t) * b.value -
                                  t * t * rest * in);
    }
    if (a.interpolation == KeyframeInterpolation::EaseInOut) {
        t = t * t * (3.0 - 2.0 * t);
    }
    return static_cast<float>(static_cast<double>(a.value) +
                              (static_cast<double>(b.value) - a.value) * t);
}

std::optional<std::int64_t> KeyframeTrack::previous(std::int64_t frame) const {
    for (auto key = keys_.rbegin(); key != keys_.rend(); ++key) {
        if (key->frame < frame) {
            return key->frame;
        }
    }
    return std::nullopt;
}

std::optional<std::int64_t> KeyframeTrack::next(std::int64_t frame) const {
    for (const Keyframe& key : keys_) {
        if (key.frame > frame) {
            return key.frame;
        }
    }
    return std::nullopt;
}

void KeyframeTrack::rescale(const FrameRate& from, const FrameRate& to) {
    if (!from.isValid() || !to.isValid() || from == to) {
        return;
    }
    std::vector<Keyframe> moved;
    moved.reserve(keys_.size());
    // Slopes are per frame: the same change over the same time.
    const auto slope = static_cast<float>(from.framesPerSecond() / to.framesPerSecond());
    for (Keyframe key : keys_) {
        key.frame = from.rescaleFrames(key.frame, to);
        key.inSlope *= slope;
        key.outSlope *= slope;
        if (!moved.empty() && moved.back().frame == key.frame) {
            moved.back() = key;
        } else {
            moved.push_back(key);
        }
    }
    keys_ = std::move(moved);
}

void KeyframeTrack::place(const std::function<std::int64_t(std::int64_t)>& place) {
    if (keys_.empty()) {
        return;
    }
    const std::int64_t first = place(keys_.front().frame);
    const std::int64_t last = place(keys_.back().frame);
    const auto before = static_cast<double>(keys_.back().frame - keys_.front().frame);
    const float slope = last == first ? 1.0F : static_cast<float>(before / static_cast<double>(last - first));
    const bool turned = place(1000000) < place(0);
    std::vector<Keyframe> moved;
    moved.reserve(keys_.size());
    for (std::size_t i = 0; i < keys_.size(); ++i) {
        Keyframe key = turned ? keys_[keys_.size() - 1 - i] : keys_[i];
        if (turned) {
            // The segment behind this key is the one that lay before it.
            const std::size_t old = keys_.size() - 1 - i;
            key.interpolation = old > 0 ? keys_[old - 1].interpolation : key.interpolation;
            std::swap(key.inSlope, key.outSlope);
        }
        key.frame = place(key.frame);
        key.inSlope *= slope;
        key.outSlope *= slope;
        if (!moved.empty() && moved.back().frame == key.frame) {
            moved.back() = key;
        } else {
            moved.push_back(key);
        }
    }
    keys_ = std::move(moved);
}

QJsonArray KeyframeTrack::toJson() const {
    QJsonArray array;
    for (const Keyframe& key : keys_) {
        QJsonArray entry{static_cast<qint64>(key.frame), static_cast<double>(key.value),
                         keyframeInterpolationId(key.interpolation)};
        if (key.tangents != KeyframeTangents::Auto) {
            entry.append(keyframeTangentsId(key.tangents));
            entry.append(static_cast<double>(key.inSlope));
            entry.append(static_cast<double>(key.outSlope));
        }
        array.append(entry);
    }
    return array;
}

KeyframeTrack KeyframeTrack::fromJson(const QJsonArray& array) {
    KeyframeTrack track;
    for (const QJsonValue& entry : array) {
        const QJsonArray key = entry.toArray();
        if (key.size() < 2 || !key[0].isDouble() || !key[1].isDouble()) {
            continue;
        }
        track.set({key[0].toInteger(), static_cast<float>(key[1].toDouble()),
                   keyframeInterpolationFromId(key.at(2).toString()),
                   keyframeTangentsFromId(key.at(3).toString()),
                   static_cast<float>(key.at(4).toDouble()), static_cast<float>(key.at(5).toDouble())});
    }
    return track;
}
