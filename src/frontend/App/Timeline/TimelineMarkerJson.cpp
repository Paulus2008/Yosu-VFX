#include "TimelineMarkerJson.h"

#include <QJsonObject>
#include <QString>

#include <algorithm>

const char* clipMarkerKindId(ClipMarkerKind kind) noexcept {
    switch (kind) {
    case ClipMarkerKind::Note: return "note";
    case ClipMarkerKind::Tracking: return "tracking";
    case ClipMarkerKind::SceneCut: return "sceneCut";
    }
    return "note";
}

QJsonArray clipMarkersToJson(const std::vector<ClipMarker>& markers) {
    QJsonArray array;
    for (const ClipMarker& marker : markers) {
        QJsonObject object{{QStringLiteral("frame"), static_cast<qint64>(marker.sourceFrame)},
                           {QStringLiteral("frames"), static_cast<qint64>(marker.frames)},
                           {QStringLiteral("kind"), QString::fromLatin1(clipMarkerKindId(marker.kind))},
                           {QStringLiteral("label"), QString::fromStdString(marker.label)}};
        if (marker.ownerNode != 0) {
            object.insert(QStringLiteral("owner"), marker.ownerNode);
        }
        if (marker.colour != 0) {
            object.insert(QStringLiteral("colour"), marker.colour);
        }
        array.append(object);
    }
    return array;
}

std::vector<ClipMarker> clipMarkersFromJson(const QJsonArray& array) {
    std::vector<ClipMarker> markers;
    for (const QJsonValue& value : array) {
        const QJsonObject object = value.toObject();
        if (!object.contains(QStringLiteral("frame"))) {
            continue;
        }
        ClipMarker marker;
        marker.sourceFrame = object.value(QStringLiteral("frame")).toInteger(0);
        marker.frames = std::max<qint64>(1, object.value(QStringLiteral("frames")).toInteger(1));
        const QString kind = object.value(QStringLiteral("kind")).toString();
        marker.kind = kind == QLatin1String("tracking")   ? ClipMarkerKind::Tracking
                      : kind == QLatin1String("sceneCut") ? ClipMarkerKind::SceneCut
                                                           : ClipMarkerKind::Note;
        marker.label = object.value(QStringLiteral("label")).toString().toStdString();
        marker.ownerNode = object.value(QStringLiteral("owner")).toInt(0);
        marker.colour = object.value(QStringLiteral("colour")).toInt(0);
        markers.push_back(std::move(marker));
    }
    std::stable_sort(markers.begin(), markers.end(), [](const ClipMarker& a, const ClipMarker& b) {
        return a.sourceFrame < b.sourceFrame;
    });
    return markers;
}
