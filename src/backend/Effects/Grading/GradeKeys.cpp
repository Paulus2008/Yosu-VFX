#include "GradeKeys.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace {

constexpr std::size_t MostNumbers = 1024; // of a damaged file

bool before(const GradeKeys::Key& key, std::int64_t frame) { return key.frame < frame; }

} // namespace

float GradeKeys::Span::value(std::size_t index, std::int64_t frame, bool circle) const {
    std::array<Keyframe, 4> track{};
    for (std::size_t key = 0; key < count; ++key) {
        track[key].frame = keys[key].frame;
        track[key].interpolation = keys[key].interpolation;
        track[key].value = index < keys[key].values.size() ? keys[key].values[index] : 0.0F;
        if (circle && key > 0) { // the short way round
            track[key].value -= std::round(track[key].value - track[key - 1].value);
        }
    }
    const float value = KeyframeTrack::sampleSegment(track.data(), count, at, static_cast<double>(frame));
    return circle ? value - std::floor(value) : value;
}

const GradeKeys::Key* GradeKeys::at(std::int64_t frame) const {
    const auto found = std::lower_bound(keys_.begin(), keys_.end(), frame, before);
    return found != keys_.end() && found->frame == frame ? &*found : nullptr;
}

const GradeKeys::Key* GradeKeys::holding(std::int64_t frame) const {
    if (keys_.empty()) {
        return nullptr;
    }
    const auto next = std::lower_bound(keys_.begin(), keys_.end(), frame, before);
    if (next == keys_.end()) {
        return &keys_.back();
    }
    if (next == keys_.begin() || next->frame == frame) {
        return &*next;
    }
    return std::prev(next)->interpolation == KeyframeInterpolation::Hold ? &*std::prev(next) : nullptr;
}

GradeKeys::Span GradeKeys::around(std::int64_t frame) const {
    const auto next = static_cast<std::size_t>(std::lower_bound(keys_.begin(), keys_.end(), frame, before) - keys_.begin());
    const std::size_t a = std::clamp<std::size_t>(next, 1, keys_.size() - 1) - 1;
    const std::size_t first = a > 0 ? a - 1 : 0;
    return {keys_.data() + first, std::min(keys_.size(), a + 3) - first, a - first};
}

void GradeKeys::set(std::int64_t frame, std::vector<float> values) {
    const auto place = std::lower_bound(keys_.begin(), keys_.end(), frame, before);
    if (place != keys_.end() && place->frame == frame) {
        place->values = std::move(values);
        return;
    }
    Key key;
    key.frame = frame;
    key.interpolation = place != keys_.begin() ? std::prev(place)->interpolation : key.interpolation;
    key.values = std::move(values);
    keys_.insert(place, std::move(key));
}

bool GradeKeys::remove(std::int64_t frame) {
    const Key* key = at(frame);
    if (key) {
        keys_.erase(keys_.begin() + (key - keys_.data()));
    }
    return key != nullptr;
}

void GradeKeys::setInterpolation(std::int64_t frame, KeyframeInterpolation interpolation) {
    if (const Key* key = at(frame)) {
        keys_[static_cast<std::size_t>(key - keys_.data())].interpolation = interpolation;
    }
}

void GradeKeys::moved(const std::function<void(KeyframeTrack&)>& change) {
    KeyframeTrack order; // its values say which key it was
    for (std::size_t index = 0; index < keys_.size(); ++index) {
        order.set(keys_[index].frame, static_cast<float>(index), keys_[index].interpolation);
    }
    change(order);
    std::vector<Key> keys;
    keys.reserve(order.keys().size());
    for (const Keyframe& key : order.keys()) {
        keys.push_back({key.frame, key.interpolation, keys_[static_cast<std::size_t>(key.value)].values});
    }
    keys_ = std::move(keys);
}

QJsonArray GradeKeys::toJson() const {
    QJsonArray array;
    for (const Key& key : keys_) {
        QJsonArray values;
        for (const float value : key.values) {
            values.append(static_cast<double>(value));
        }
        array.append(QJsonArray{static_cast<double>(key.frame), keyframeInterpolationId(key.interpolation), values});
    }
    return array;
}

GradeKeys GradeKeys::fromJson(const QJsonArray& array) {
    GradeKeys keys;
    for (const QJsonValue& entry : array) {
        const QJsonArray parts = entry.toArray();
        const QJsonArray numbers = parts.at(2).toArray();
        if (numbers.isEmpty() || static_cast<std::size_t>(numbers.size()) > MostNumbers) {
            continue;
        }
        std::vector<float> values;
        values.reserve(static_cast<std::size_t>(numbers.size()));
        for (const QJsonValue& number : numbers) {
            const auto value = static_cast<float>(number.toDouble());
            values.push_back(std::isfinite(value) ? value : 0.0F);
        }
        const auto frame = static_cast<std::int64_t>(parts.at(0).toDouble());
        keys.set(frame, std::move(values));
        keys.setInterpolation(frame, keyframeInterpolationFromId(parts.at(1).toString()));
    }
    return keys;
}
