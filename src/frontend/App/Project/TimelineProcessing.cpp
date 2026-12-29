#include "TimelineProcessing.h"

#include "backend/Effects/Grading/ColorCorrection.h"

#include <QJsonArray>

QJsonObject TimelineProcessing::toJson() const {
    return {{QStringLiteral("effects"), effects.toJson()},
            {QStringLiteral("audioMix"), audioMix.toJson()}};
}

TimelineProcessing TimelineProcessing::fromJson(const QJsonObject& object) {
    TimelineProcessing processing;
    processing.effects = EffectStack::fromJson(object.value(QStringLiteral("effects")).toArray());
    std::vector<float> values;
    for (const QJsonValue& value : object.value(QStringLiteral("grade")).toArray()) {
        values.push_back(static_cast<float>(value.toDouble()));
    }
    const ColorCorrection grade = ColorCorrection::fromValues(values);
    if (!values.empty() && !grade.isIdentity()) {
        EffectInstance instance = grade.toInstance();
        instance.enabled = object.value(QStringLiteral("gradeEnabled")).toBool(true);
        processing.effects.insert(0, std::move(instance));
    }
    processing.audioMix = AudioMix::fromJson(object.value(QStringLiteral("audioMix")).toObject());
    return processing;
}
