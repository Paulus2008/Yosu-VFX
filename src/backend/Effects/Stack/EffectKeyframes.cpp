#include "EffectKeyframes.h"

#include <QJsonObject>
#include <QJsonValue>

#include <algorithm>
#include <utility>

// --- EffectAnimation ----------------------------------------------------------

EffectAnimation::Entry* EffectAnimation::find(int valueIndex) {
    for (Entry& entry : tracks_) {
        if (entry.valueIndex == valueIndex) {
            return &entry;
        }
    }
    return nullptr;
}

const EffectAnimation::Entry* EffectAnimation::find(int valueIndex) const {
    for (const Entry& entry : tracks_) {
        if (entry.valueIndex == valueIndex) {
            return &entry;
        }
    }
    return nullptr;
}

bool EffectAnimation::isAnimated(int valueIndex) const {
    const Entry* entry = find(valueIndex);
    return entry && !entry->track.isEmpty();
}

const KeyframeTrack* EffectAnimation::track(int valueIndex) const {
    const Entry* entry = find(valueIndex);
    return entry ? &entry->track : nullptr;
}

void EffectAnimation::setKey(int valueIndex, std::int64_t frame, float value) {
    if (valueIndex < 0) {
        return;
    }
    Entry* entry = find(valueIndex);
    if (!entry) {
        const auto position = std::lower_bound(
            tracks_.begin(), tracks_.end(), valueIndex,
            [](const Entry& e, int wanted) { return e.valueIndex < wanted; });
        entry = &*tracks_.insert(position, Entry{valueIndex, {}});
    }
    entry->track.set(frame, value);
}

bool EffectAnimation::removeKey(int valueIndex, std::int64_t frame) {
    Entry* entry = find(valueIndex);
    if (!entry || !entry->track.remove(frame)) {
        return false;
    }
    if (entry->track.isEmpty()) {
        clear(valueIndex);
    }
    return true;
}

void EffectAnimation::setTrack(int valueIndex, KeyframeTrack track) {
    clear(valueIndex);
    if (valueIndex < 0 || track.isEmpty()) {
        return;
    }
    const auto position = std::lower_bound(tracks_.begin(), tracks_.end(), valueIndex,
                                           [](const Entry& e, int wanted) { return e.valueIndex < wanted; });
    tracks_.insert(position, Entry{valueIndex, std::move(track)});
}

void EffectAnimation::clear(int valueIndex) {
    tracks_.erase(std::remove_if(tracks_.begin(), tracks_.end(),
                                 [valueIndex](const Entry& e) { return e.valueIndex == valueIndex; }),
                  tracks_.end());
}

bool EffectAnimation::hasKey(int valueIndex, std::int64_t frame) const {
    const Entry* entry = find(valueIndex);
    return entry && entry->track.at(frame) != nullptr;
}

std::vector<float> EffectAnimation::apply(std::vector<float> values, std::int64_t frame) const {
    for (const Entry& entry : tracks_) {
        if (entry.valueIndex < static_cast<int>(values.size()) && !entry.track.isEmpty()) {
            values[static_cast<std::size_t>(entry.valueIndex)] = entry.track.valueAt(frame);
        }
    }
    return values;
}

void EffectAnimation::rescale(const FrameRate& from, const FrameRate& to) {
    for (Entry& entry : tracks_) {
        entry.track.rescale(from, to);
    }
}

void EffectAnimation::moveKeys(const std::function<std::int64_t(std::int64_t)>& place) {
    for (Entry& entry : tracks_) {
        entry.track.place(place);
    }
}

QJsonArray EffectAnimation::toJson() const {
    QJsonArray array;
    for (const Entry& entry : tracks_) {
        array.append(QJsonObject{{QStringLiteral("value"), entry.valueIndex},
                                 {QStringLiteral("keys"), entry.track.toJson()}});
    }
    return array;
}

EffectAnimation EffectAnimation::fromJson(const QJsonArray& array) {
    EffectAnimation animation;
    for (const QJsonValue& value : array) {
        const QJsonObject object = value.toObject();
        const int index = object.value(QStringLiteral("value")).toInt(-1);
        const KeyframeTrack track =
            KeyframeTrack::fromJson(object.value(QStringLiteral("keys")).toArray());
        if (index < 0 || track.isEmpty()) {
            continue;
        }
        for (const Keyframe& key : track.keys()) {
            animation.setKey(index, key.frame, key.value);
        }
        // Keep the modes (setKey creates linear keys).
        animation.find(index)->track = track;
    }
    return animation;
}

std::vector<std::int64_t> EffectAnimation::keyFrames() const {
    std::vector<std::int64_t> frames;
    for (const Entry& entry : tracks_) {
        for (const Keyframe& key : entry.track.keys()) {
            frames.push_back(key.frame);
        }
    }
    std::sort(frames.begin(), frames.end());
    frames.erase(std::unique(frames.begin(), frames.end()), frames.end());
    return frames;
}
