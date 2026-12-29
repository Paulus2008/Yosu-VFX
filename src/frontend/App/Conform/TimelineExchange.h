#pragma once

#include "App/Project/ProjectSnapshot.h"
#include "backend/Conform/ExchangeTimeline.h"
#include "backend/Conform/MediaMatcher.h"

#include <QHash>

// Between a timeline of the project and the form cuts are exchanged in.
// Only data: any thread.
namespace TimelineExchange {

using Originals = QHash<QString, MediaMatcher::Original>; // by path

// `whole`: with everything only this program knows (.otio).
ExchangeTimeline fromRecord(const TimelineRecord& record, const QString& name, const Originals& media, bool whole);

// `chosen`: the file of each clip; an empty path leaves the one of the list,
// which is then offline. `base`: colour and all else a cut says nothing about.
TimelineRecord toRecord(const ExchangeTimeline& timeline, const std::vector<MediaMatcher::Original>& chosen, const TimelineSettings& base);

} // namespace TimelineExchange
