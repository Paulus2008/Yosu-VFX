#pragma once

#include "TimelineModel.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QString>

#include <optional>

// The project form of a timeline: its clips, and "editing": markers, captions,
// tracks and the patch of the source monitor {"markers", "captions", "tracks",
// "videoTarget", "audioTarget"}. Only data, so any thread may do it with a
// timeline of its own.
namespace TimelineJson {

// The patch of the source monitor; -1: none chosen (the audio follows the
// video, the video is the first track).
struct Targets {
    int video = -1;
    int audio = -1;
};

// Everything but the id. Nothing if media or place are damaged.
QJsonObject fromClip(const TimelineClip& clip);
std::optional<TimelineClip> toClip(const QJsonObject& object);

QJsonArray clips(const TimelineModel& timeline);
QJsonObject editing(const TimelineModel& timeline, const Targets& targets);

// A whole timeline, in frames of `rate`; without `editing` on the starting
// tracks. On failure `timeline` stays as it is.
bool read(const QJsonArray& clips, const QJsonObject& editing, const FrameRate& rate, TimelineModel* timeline,
          Targets* targets, QString* errorMessage);

} // namespace TimelineJson
