#pragma once

#include "TimelineModel.h"

#include <QJsonArray>

#include <vector>

// Project form of clip markers: [{"frame", "frames", "kind", "label",
// "owner", "colour"}, ...]. Unknown kinds load as notes.
QJsonArray clipMarkersToJson(const std::vector<ClipMarker>& markers);
std::vector<ClipMarker> clipMarkersFromJson(const QJsonArray& array);
const char* clipMarkerKindId(ClipMarkerKind kind) noexcept;
