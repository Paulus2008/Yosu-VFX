#include "LevelAutomation.h"

#include <algorithm>

bool LevelAutomation::isOff() const noexcept {
    const auto& keys = keys_.keys();
    return keys.empty() ? value_ <= MinimumDb
                        : std::all_of(keys.begin(), keys.end(), [](const Keyframe& key) {
                              return key.value <= MinimumDb &&
                                     key.interpolation != KeyframeInterpolation::Bezier;
                          });
}

float LevelAutomation::at(double timelineFrame) const noexcept {
    // Bézier segments may leave the range between two keys.
    return keys_.isEmpty() ? value_
                           : std::clamp(keys_.sample(timelineFrame), MinimumDb, maximum_);
}

void LevelAutomation::edit(std::int64_t frame, float valueDb) {
    const float value = std::clamp(valueDb, MinimumDb, maximum_);
    if (isAnimated()) {
        keys_.set(frame, value);
    } else {
        value_ = value;
    }
}

void LevelAutomation::toggleKey(std::int64_t frame) {
    const float here = at(static_cast<double>(frame));
    if (!keys_.remove(frame)) {
        keys_.set(frame, here);
    } else if (keys_.isEmpty()) {
        value_ = here;
    }
}

void LevelAutomation::shift(std::int64_t from, std::int64_t distance) {
    if (isAnimated()) {
        const float here = at(static_cast<double>(from));
        keys_.shift(from, distance);
        value_ = keys_.isEmpty() ? here : value_;
    }
}

QJsonObject LevelAutomation::toJson() const {
    QJsonObject object{{QStringLiteral("db"), static_cast<double>(value_)}};
    if (isAnimated()) {
        object.insert(QStringLiteral("keys"), keys_.toJson());
    }
    return object;
}

LevelAutomation LevelAutomation::fromJson(const QJsonObject& object, LevelAutomation level) {
    level.value_ = std::clamp(static_cast<float>(object.value(QStringLiteral("db")).toDouble(level.value_)),
                              MinimumDb, level.maximum_);
    level.keys_ = KeyframeTrack::fromJson(object.value(QStringLiteral("keys")).toArray());
    return level;
}
