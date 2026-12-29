#include "CameraBakeHistory.h"

#include <QJsonObject>
#include <QJsonValue>

CameraBakeHistory CameraBakeHistory::pushed(CameraBakeStep step) const {
    CameraBakeHistory result = *this;
    result.steps.push_back(std::move(step));
    if (result.steps.size() > MaximumSteps) {
        result.steps.erase(result.steps.begin(),
                           result.steps.begin() + static_cast<std::ptrdiff_t>(result.steps.size() - MaximumSteps));
    }
    return result;
}

CameraBakeHistory CameraBakeHistory::popped() const {
    CameraBakeHistory result = *this;
    if (!result.steps.empty()) {
        result.steps.pop_back();
    }
    return result;
}

void CameraBakeHistory::rescale(const FrameRate& from, const FrameRate& to) {
    for (CameraBakeStep& step : steps) {
        for (CameraBakeCamera& camera : step.cameras) {
            for (CameraBakeChannel& channel : camera.channels) {
                channel.keys.rescale(from, to);
            }
        }
    }
}

QJsonArray CameraBakeHistory::toJson() const {
    QJsonArray result;
    for (const CameraBakeStep& step : steps) {
        QJsonArray cameras;
        for (const CameraBakeCamera& camera : step.cameras) {
            QJsonArray channels;
            for (const CameraBakeChannel& channel : camera.channels) {
                QJsonObject entry{{QStringLiteral("value"), channel.valueIndex},
                                  {QStringLiteral("static"), static_cast<double>(channel.value)}};
                if (!channel.keys.isEmpty()) {
                    entry.insert(QStringLiteral("keys"), channel.keys.toJson());
                }
                channels.append(entry);
            }
            cameras.append(QJsonObject{{QStringLiteral("node"), camera.nodeId},
                                       {QStringLiteral("channels"), channels}});
        }
        result.append(QJsonObject{{QStringLiteral("keys"), step.keys}, {QStringLiteral("cameras"), cameras}});
    }
    return result;
}

CameraBakeHistory CameraBakeHistory::fromJson(const QJsonArray& array) {
    CameraBakeHistory history;
    for (const QJsonValue& stepValue : array) {
        const QJsonObject stepObject = stepValue.toObject();
        CameraBakeStep step;
        step.keys = stepObject.value(QStringLiteral("keys")).toInt();
        for (const QJsonValue& cameraValue : stepObject.value(QStringLiteral("cameras")).toArray()) {
            const QJsonObject cameraObject = cameraValue.toObject();
            CameraBakeCamera camera;
            camera.nodeId = cameraObject.value(QStringLiteral("node")).toInt();
            for (const QJsonValue& channelValue : cameraObject.value(QStringLiteral("channels")).toArray()) {
                const QJsonObject channelObject = channelValue.toObject();
                CameraBakeChannel channel;
                channel.valueIndex = channelObject.value(QStringLiteral("value")).toInt(-1);
                channel.value = static_cast<float>(channelObject.value(QStringLiteral("static")).toDouble());
                channel.keys = KeyframeTrack::fromJson(channelObject.value(QStringLiteral("keys")).toArray());
                if (channel.valueIndex >= 0) {
                    camera.channels.push_back(std::move(channel));
                }
            }
            if (camera.nodeId > 0) {
                step.cameras.push_back(std::move(camera));
            }
        }
        if (!step.cameras.empty()) {
            history.steps.push_back(std::move(step));
        }
    }
    if (history.steps.size() > MaximumSteps) {
        history.steps.erase(history.steps.begin(),
                            history.steps.begin() + static_cast<std::ptrdiff_t>(history.steps.size() - MaximumSteps));
    }
    return history;
}
