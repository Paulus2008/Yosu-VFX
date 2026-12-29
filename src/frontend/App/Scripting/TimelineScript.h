#pragma once

#include "App/Timeline/TimelineModel.h"

#include <QJsonArray>
#include <QJsonObject>

#include <functional>
#include <optional>

// A timeline as scripts see it. Only data: works on any TimelineModel.
namespace TimelineScript {

// A file of the media bin, all of it; none: unknown.
using Sources = std::function<std::optional<SourceRange>(const QString& path)>;

// Tracks, clips, markers, length, playhead.
QJsonObject describe(const TimelineModel& timeline);

// {"do": "add" | "move" | "trim" | "split" | "remove" | "set" | "mark" | "unmark", ...} in
// their order (resources/scripting/yosu.py says what each takes). Returns a result
// for each: the id of a new clip, else true. Throws ScriptError; `timeline` is then
// half edited, so give it a copy.
QJsonArray edit(TimelineModel& timeline, const QJsonArray& edits, const Sources& sources);

// A track by id, name or "V1", "A2".
int trackOf(const TimelineModel& timeline, const QJsonValue& track);

} // namespace TimelineScript
