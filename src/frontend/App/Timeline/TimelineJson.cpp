#include "TimelineJson.h"

#include "TimelineEffectRules.h"
#include "TimelineMarkerJson.h"

#include "backend/Effects/Catalog/ClipLook.h"
#include "backend/Effects/Grading/ColorGrade.h"
#include "backend/Effects/Stack/EffectStack.h"

#include <QCoreApplication>
#include <QSet>

#include <algorithm>
#include <limits>
#include <tuple>
#include <utility>

namespace {

QString tr(const char* text) {
    return QCoreApplication::translate("TimelineJson", text);
}

// TransitionShape in project files; a plain one is not written.
void insertShape(QJsonObject* object, const QString& key, const TransitionStyle& style) {
    const TransitionShape& shape = style.shape;
    if (shape == TransitionShape::of(style.kind)) {
        return;
    }
    const auto& colour = shape.colour;
    object->insert(key, QJsonObject{{QStringLiteral("turn"), shape.turn},
                                    {QStringLiteral("softness"), shape.softness},
                                    {QStringLiteral("borderWidth"), shape.borderWidth},
                                    {QStringLiteral("borderColour"), QJsonArray{colour[0], colour[1], colour[2]}},
                                    {QStringLiteral("motionBlur"), shape.motionBlur},
                                    {QStringLiteral("amount"), shape.amount}});
}

TransitionShape shapeFromJson(const QJsonObject& object, TransitionKind kind) {
    TransitionShape shape = TransitionShape::of(kind);
    const auto number = [&object](const char* key, float low, float high, float missing) {
        return std::clamp(static_cast<float>(object.value(QLatin1String(key)).toDouble(static_cast<double>(missing))), low, high);
    };
    shape.turn = number("turn", -360.0F, 360.0F, shape.turn);
    shape.softness = number("softness", 0.0F, TransitionShape::MaximumSoftness, shape.softness);
    shape.borderWidth = number("borderWidth", 0.0F, TransitionShape::MaximumBorder, shape.borderWidth);
    shape.motionBlur = number("motionBlur", 0.0F, 1.0F, shape.motionBlur);
    shape.amount = number("amount", 0.0F, 1.0F, shape.amount);
    const QJsonArray colour = object.value(QStringLiteral("borderColour")).toArray();
    for (int channel = 0; channel < 3 && colour.size() == 3; ++channel) {
        shape.colour[static_cast<std::size_t>(channel)] = static_cast<float>(colour[channel].toDouble(1.0));
    }
    return shape;
}

// The style of a fade under "<fade>Kind" and "<fade>Shape"; without a kind
// the fade is one from / to black, as in older projects.
void insertFadeStyle(QJsonObject* object, const QString& fade, const TransitionStyle& style) {
    if (style.kind != TransitionKind::DipToBlack) {
        object->insert(fade + QStringLiteral("Kind"),
                       TimelineEffect{TimelineEffect::Kind::Transition, style.kind}.id());
        insertShape(object, fade + QStringLiteral("Shape"), style);
    }
}

TransitionStyle fadeStyleFromJson(const QJsonObject& object, const QString& fade) {
    const QString kind = object.value(fade + QStringLiteral("Kind")).toString();
    if (kind.isEmpty()) {
        return TransitionKind::DipToBlack;
    }
    const TransitionKind known = transitionKindFromId(kind.toStdString());
    return {known, shapeFromJson(object.value(fade + QStringLiteral("Shape")).toObject(), known)};
}


QJsonArray tracksToJson(const TimelineTracks& tracks) {
    QJsonArray list;
    for (const TimelineTrack& track : tracks) {
        QJsonObject value{{QStringLiteral("id"), track.id},
                          {QStringLiteral("type"), track.type == TimelineTrackType::Video ? QStringLiteral("video")
                                                                                          : QStringLiteral("audio")}};
        if (!track.customName.empty()) {
            value.insert(QStringLiteral("name"), QString::fromStdString(track.customName));
        }
        for (const auto& [key, on] : {std::pair("locked", track.locked), std::pair("muted", track.muted),
                                      std::pair("solo", track.solo)}) {
            if (on) {
                value.insert(QLatin1String(key), true);
            }
        }
        list.append(value);
    }
    return list;
}

// The tracks of a project; empty: the list is damaged. Projects from before
// there was one have the starting tracks and "lockedTracks".
TimelineTracks tracksFromJson(const QJsonObject& editing) {
    TimelineTracks tracks;
    if (!editing.contains(QStringLiteral("tracks"))) {
        tracks = TimelineModel::startingTracks();
        const QJsonArray locked = editing.value(QStringLiteral("lockedTracks")).toArray();
        for (TimelineTrack& track : tracks) {
            track.locked = locked.contains(track.id);
        }
        return tracks;
    }
    QSet<int> ids;
    bool types[2] = {false, false};
    for (const QJsonValue& each : editing.value(QStringLiteral("tracks")).toArray()) {
        const QJsonObject value = each.toObject();
        TimelineTrack track;
        track.id = value.value(QStringLiteral("id")).toInt(-1);
        const bool audio = value.value(QStringLiteral("type")).toString() == QStringLiteral("audio");
        track.type = audio ? TimelineTrackType::Audio : TimelineTrackType::Video;
        track.customName = value.value(QStringLiteral("name")).toString().toStdString();
        track.locked = value.value(QStringLiteral("locked")).toBool();
        track.muted = value.value(QStringLiteral("muted")).toBool();
        track.solo = value.value(QStringLiteral("solo")).toBool();
        if (track.id < 1 || ids.contains(track.id)) {
            return {};
        }
        ids.insert(track.id);
        types[audio ? 1 : 0] = true;
        tracks.push_back(std::move(track));
    }
    return types[0] && types[1] ? tracks : TimelineTracks();
}

} // namespace

QJsonObject TimelineJson::fromClip(const TimelineClip& clip) {
    QJsonObject value;
    value.insert(QStringLiteral("source"), QString::fromUtf8(clip.sourcePath.c_str()));
    value.insert(QStringLiteral("trackId"), clip.trackId);
    value.insert(QStringLiteral("startFrame"), clip.startFrame);
    value.insert(QStringLiteral("durationFrames"), clip.durationFrames);
    value.insert(QStringLiteral("sourceStartFrame"), clip.sourceStartFrame);
    value.insert(QStringLiteral("linkGroupId"), clip.linkGroupId);
    if (clip.audioStream >= 0) {
        value.insert(QStringLiteral("audioStream"), clip.audioStream);
    }
    if (clip.multicam.group != 0) {
        value.insert(QStringLiteral("multicam"), QJsonObject{{QStringLiteral("group"), clip.multicam.group},
                                                             {QStringLiteral("offset"), clip.multicam.offset}});
    }
    if (clip.disabled) {
        value.insert(QStringLiteral("disabled"), true);
    }
    if (clip.colour > 0) {
        value.insert(QStringLiteral("colour"), clip.colour);
    }
    if (clip.sourceRate.isValid()) {
        value.insert(QStringLiteral("sourceRate"),
                     QString::fromStdString(clip.sourceRate.id()));
        value.insert(QStringLiteral("sourceFrameCount"),
                     static_cast<qint64>(clip.sourceFrameCount));
    }
    if (clip.effects && !clip.effects->isDefault()) {
        value.insert(QStringLiteral("effects"), clip.effects->toJson());
    }
    if (clip.grade && *clip.grade != ColorGrade{}) {
        value.insert(QStringLiteral("grade"), clip.grade->toJson());
    }
    if (!clip.retime.isNeutral()) {
        QJsonObject retime{{QStringLiteral("speedPermille"), clip.retime.speedPermille},
                           {QStringLiteral("reverse"), clip.retime.reverse}};
        if (clip.retime.sampling) {
            retime.insert(QStringLiteral("sampling"), static_cast<int>(*clip.retime.sampling));
        }
        value.insert(QStringLiteral("retime"), retime);
    }
    if (clip.look) {
        value.insert(QStringLiteral("look"), ClipLook::toJson(*clip.look));
    }
    if (clip.transitionFrames > 0) {
        value.insert(QStringLiteral("transitionFrames"), clip.transitionFrames);
        value.insert(QStringLiteral("transition"),
                     TimelineEffect{TimelineEffect::Kind::Transition, clip.transition.kind}.id());
        insertShape(&value, QStringLiteral("transitionShape"), clip.transition);
        if (clip.transition.alignment != TransitionAlignment::Center) {
            value.insert(QStringLiteral("transitionAlignment"),
                         clip.transition.alignment == TransitionAlignment::StartAtCut ? QStringLiteral("start")
                                                                                      : QStringLiteral("end"));
        }
    }
    if (clip.fadeInFrames > 0) {
        value.insert(QStringLiteral("fadeInFrames"), clip.fadeInFrames);
        insertFadeStyle(&value, QStringLiteral("fadeIn"), clip.fadeIn);
    }
    if (!clip.markers.empty()) {
        value.insert(QStringLiteral("markers"), clipMarkersToJson(clip.markers));
    }
    if (clip.fadeOutFrames > 0) {
        value.insert(QStringLiteral("fadeOutFrames"), clip.fadeOutFrames);
        insertFadeStyle(&value, QStringLiteral("fadeOut"), clip.fadeOut);
    }

    return value;
}

std::optional<TimelineClip> TimelineJson::toClip(const QJsonObject& object) {
    const auto number = [&object](const char* key, int missing) { return object.value(QLatin1String(key)).toInt(missing); };
    const QString source = object.value(QStringLiteral("source")).toString();
    TimelineClip clip;
    clip.sourcePath = source.toStdString();
    clip.trackId = number("trackId", -1);
    clip.startFrame = number("startFrame", -1);
    clip.durationFrames = number("durationFrames", -1);
    clip.sourceStartFrame = number("sourceStartFrame", 0);
    clip.linkGroupId = number("linkGroupId", 0);
    clip.sourceRate = FrameRate::fromId(object.value(QStringLiteral("sourceRate")).toString().toStdString(), FrameRate(0, 1));
    clip.sourceFrameCount = clip.sourceRate.isValid()
        ? std::max<qint64>(0, object.value(QStringLiteral("sourceFrameCount")).toInteger(0)) : 0;
    // A still has no first frame: it reaches as far to the left as one pulls it.
    if (source.isEmpty() || clip.startFrame < 0 || clip.durationFrames < 1 || clip.linkGroupId < 0 ||
        clip.startFrame > std::numeric_limits<int>::max() - clip.durationFrames ||
        (clip.sourceStartFrame < 0 && clip.sourceFrameCount > 0)) {
        return std::nullopt;
    }
    if (const QJsonObject multicam = object.value(QStringLiteral("multicam")).toObject(); !multicam.isEmpty()) {
        clip.multicam = {std::max(0, multicam.value(QStringLiteral("group")).toInt()), multicam.value(QStringLiteral("offset")).toInt()};
    }
    clip.audioStream = std::max(-1, number("audioStream", -1));
    clip.disabled = object.value(QStringLiteral("disabled")).toBool();
    clip.colour = std::max(0, number("colour", 0));
    if (const QJsonArray effects = object.value(QStringLiteral("effects")).toArray(); !effects.isEmpty()) {
        clip.effects = std::make_shared<const EffectStack>(EffectStack::fromJson(effects));
    }
    clip.markers = clipMarkersFromJson(object.value(QStringLiteral("markers")).toArray());
    if (const QJsonObject grade = object.value(QStringLiteral("grade")).toObject(); !grade.isEmpty()) {
        clip.grade = std::make_shared<const ColorGrade>(ColorGrade::fromJson(grade));
    }
    if (EffectInstance look; ClipLook::fromJson(object.value(QStringLiteral("look")).toObject(), &look)) {
        clip.look = std::make_shared<const EffectInstance>(std::move(look));
    }

    const QJsonObject retiming = object.value(QStringLiteral("retime")).toObject();
    clip.retime.speedPermille = std::clamp(retiming.value(QStringLiteral("speedPermille")).toInt(ClipRetime::Normal),
                                           ClipRetime::Slowest, ClipRetime::Fastest);
    clip.retime.reverse = retiming.value(QStringLiteral("reverse")).toBool() && clip.sourceFrameCount > 0;
    if (const int sampling = retiming.value(QStringLiteral("sampling")).toInt(-1);
        sampling >= 0 && sampling <= static_cast<int>(FrameRateConversion::Blend)) {
        clip.retime.sampling = static_cast<FrameRateConversion>(sampling);
    }

    const TransitionKind kind = transitionKindFromId(object.value(QStringLiteral("transition")).toString().toStdString());
    const QString alignment = object.value(QStringLiteral("transitionAlignment")).toString();
    clip.transition = {kind, shapeFromJson(object.value(QStringLiteral("transitionShape")).toObject(), kind),
                       alignment == QStringLiteral("start") ? TransitionAlignment::StartAtCut
                       : alignment == QStringLiteral("end") ? TransitionAlignment::EndAtCut
                                                            : TransitionAlignment::Center};
    // "dissolveFrames": projects before the transition kinds
    clip.transitionFrames = std::max(0, number("transitionFrames", number("dissolveFrames", 0)));
    clip.fadeIn = fadeStyleFromJson(object, QStringLiteral("fadeIn"));
    clip.fadeOut = fadeStyleFromJson(object, QStringLiteral("fadeOut"));
    clip.fadeInFrames = std::max(0, number("fadeInFrames", 0));
    clip.fadeOutFrames = std::max(0, number("fadeOutFrames", 0));
    return clip;
}

QJsonArray TimelineJson::clips(const TimelineModel& timeline) {
    QJsonArray list;
    for (const TimelineClip& clip : timeline.clips()) {
        list.append(fromClip(clip));
    }
    return list;
}

QJsonObject TimelineJson::editing(const TimelineModel& timeline, const Targets& targets) {
    QJsonObject editing;
    if (!timeline.markers().empty()) {
        editing.insert(QStringLiteral("markers"), clipMarkersToJson(timeline.markers()));
    }
    if (!(*timeline.captions() == CaptionTrack())) {
        editing.insert(QStringLiteral("captions"), timeline.captions()->toJson());
    }
    editing.insert(QStringLiteral("tracks"), tracksToJson(timeline.tracks()));
    editing.insert(QStringLiteral("videoTarget"), targets.video);
    if (targets.audio >= 0) { // else it follows the video
        editing.insert(QStringLiteral("audioTarget"), targets.audio);
    }
    return editing;
}

namespace {

// Projects from before clips were linked: picture and sound of one place
// belong together.
void linkOldPairs(TimelineModel* timeline) {
    struct Place {
        const TimelineClip* clip;
        std::size_t order;
    };
    const auto key = [](const Place& place) {
        const TimelineClip& clip = *place.clip;
        return std::tie(clip.startFrame, clip.durationFrames, clip.sourceStartFrame, clip.sourcePath);
    };
    std::vector<Place> alone;
    for (std::size_t index = 0; index < timeline->clips().size(); ++index) {
        if (timeline->clips()[index].linkGroupId == 0) {
            alone.push_back({&timeline->clips()[index], index});
        }
    }
    std::sort(alone.begin(), alone.end(), [&key](const Place& a, const Place& b) {
        return key(a) != key(b) ? key(a) < key(b) : a.order < b.order;
    });
    for (std::size_t first = 0; first < alone.size(); ++first) {
        for (std::size_t second = first + 1; second < alone.size() && key(alone[second]) == key(alone[first]); ++second) {
            const TimelineClip& a = *alone[first].clip;
            const TimelineClip& b = *alone[second].clip;
            if (a.linkGroupId == 0 && b.linkGroupId == 0 && a.retime == b.retime && timeline->linkClips(a.id, b.id)) {
                break;
            }
        }
    }
}

} // namespace

bool TimelineJson::read(const QJsonArray& clips, const QJsonObject& editing, const FrameRate& rate, TimelineModel* timeline,
                        Targets* targets, QString* errorMessage) {
    const auto fail = [errorMessage](const QString& message) {
        if (errorMessage) {
            *errorMessage = message;
        }
        return false;
    };
    TimelineTracks tracks = tracksFromJson(editing);
    if (tracks.empty()) {
        return fail(tr("The track list is damaged."));
    }
    std::vector<TimelineClip> records;
    records.reserve(static_cast<std::size_t>(clips.size()));
    for (int index = 0; index < clips.size(); ++index) {
        if (!clips.at(index).isObject()) {
            return fail(tr("Clip %1 is not a JSON object.").arg(index + 1));
        }
        std::optional<TimelineClip> clip = toClip(clips.at(index).toObject());
        if (!clip || std::none_of(tracks.begin(), tracks.end(), [&clip](const TimelineTrack& track) { return track.id == clip->trackId; })) {
            return fail(tr("Clip %1 has invalid media or timing data.").arg(index + 1));
        }
        clip->id = index + 1;
        records.push_back(std::move(*clip));
    }
    TimelineModel candidate = TimelineModel::of(std::move(records), std::move(tracks), rate);
    const TimelineLanes& lanes = candidate.lanes();
    for (const TimelineLanes::Lane& lane : lanes.lanes()) {
        for (int slot = lane.begin() + 1; slot < lane.end(); ++slot) {
            if (lanes.start(slot) < lanes.end(slot - 1)) {
                return fail(tr("Clip %1 overlaps another clip or is out of range.")
                                .arg(std::max(lanes.clipIndex(slot), lanes.clipIndex(slot - 1)) + 1));
            }
        }
    }
    linkOldPairs(&candidate);
    candidate.setMarkers(clipMarkersFromJson(editing.value(QStringLiteral("markers")).toArray()));
    candidate.setCaptions(CaptionTrack::fromJson(editing.value(QStringLiteral("captions")).toObject()));
    candidate.setTimecode(*timeline);
    *timeline = std::move(candidate);

    targets->video = editing.value(QStringLiteral("videoTarget")).toInt(-1);
    targets->audio = editing.value(QStringLiteral("audioTarget")).toInt(-1);
    if (!timeline->isVideoTrack(targets->video)) {
        targets->video = -1;
    }
    if (timeline->isVideoTrack(targets->audio)) {
        targets->audio = -1;
    }
    return true;
}
