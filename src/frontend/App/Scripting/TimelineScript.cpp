#include "TimelineScript.h"

#include "ScriptArguments.h"

#include "backend/Effects/Catalog/EffectCatalog.h"
#include "backend/ImageIO/MediaAddress.h"

#include <algorithm>
#include <cmath>

namespace {

QString tr(const char* text) { return QCoreApplication::translate("TimelineScript", text); }

const TimelineClip& clipOf(const TimelineModel& timeline, const ScriptArguments& of) {
    const int id = of.whole("clip");
    const TimelineClip* clip = timeline.clipById(id);
    if (!clip) {
        throw ScriptError{tr("There is no clip %1.").arg(id)};
    }
    if (timeline.isTrackLocked(clip->trackId)) {
        throw ScriptError{tr("The track of clip %1 is locked.").arg(id)};
    }
    return *clip;
}

int add(TimelineModel& timeline, const ScriptArguments& of, const TimelineScript::Sources& sources) {
    const QString media = of.text("media");
    std::optional<SourceRange> source = sources(media);
    if (!source) {
        throw ScriptError{tr("%1 is not in the media bin, or its length is unknown.").arg(media)};
    }
    const bool still = !source->rate.isValid();
    const int length = source->duration;
    source->video = source->video && of.on("video", true);
    source->audio = source->audio && of.on("audio", true);
    source->start = of.whole("source_start", 0, still ? 0 : length - 1, 0);
    source->duration = of.whole("duration", 1, still ? ScriptArguments::MaximumFrame : length - source->start, length - source->start);
    SourcePatch patch;
    if (of.has("track")) {
        const int track = TimelineScript::trackOf(timeline, of.value("track"));
        if (timeline.isVideoTrack(track)) {
            if (!source->video) {
                throw ScriptError{tr("%1 has no picture for a video track.").arg(media)};
            }
        } else if (source->video) {
            source->video = false; // only its sound, there
        }
        patch.video = patch.audio = timeline.trackPosition(track);
    }
    const EditResult result = timeline.placeSource(SourceEdit::Overwrite, *source, patch, of.whole("start", 0));
    switch (result.problem) {
    case EditProblem::None: return result.clipId;
    case EditProblem::TrackLocked: throw ScriptError{tr("The track is locked.")};
    default: throw ScriptError{tr("There is nothing to place.")};
    }
}

void move(TimelineModel& timeline, const ScriptArguments& of) {
    const TimelineClip clip = clipOf(timeline, of);
    const int track = of.has("track") ? TimelineScript::trackOf(timeline, of.value("track")) : clip.trackId;
    const int start = of.whole("start", 0);
    if (track == clip.trackId && start == clip.startFrame) {
        return;
    }
    const bool linked = of.on("linked", true) && clip.linkGroupId > 0;
    if (!(linked ? timeline.moveLinkedClip(clip.id, track, start) : timeline.moveClip(clip.id, track, start)) ||
        timeline.clipById(clip.id)->startFrame != start) {
        throw ScriptError{tr("Clip %1 cannot go to frame %2: something is in the way, or the track does not fit.").arg(clip.id).arg(start)};
    }
}

void trim(TimelineModel& timeline, const ScriptArguments& of) {
    const TimelineClip clip = clipOf(timeline, of);
    const bool linked = of.on("linked", true);
    const auto refuse = [&clip](int frame) { throw ScriptError{tr("Clip %1 cannot be trimmed to frame %2.").arg(clip.id).arg(frame)}; };
    // The end first: a new start may lie behind the old end.
    if (of.has("end")) {
        const int end = of.whole("end", 1);
        if (static_cast<long long>(end) - clip.startFrame + clip.sourceStartFrame > timeline.availableFrames(clip)) {
            refuse(end);
        }
        if (end != clip.endFrame()) {
            linked ? timeline.trimLinkedRight(clip.id, end) : timeline.trimRight(clip.id, end);
        }
        if (timeline.clipById(clip.id)->endFrame() != end) {
            refuse(end);
        }
    }
    if (of.has("start")) {
        const int start = of.whole("start", 0);
        if (start != clip.startFrame) {
            linked ? timeline.trimLinkedLeft(clip.id, start) : timeline.trimLeft(clip.id, start);
        }
        if (timeline.clipById(clip.id)->startFrame != start) {
            refuse(start);
        }
    }
}

int split(TimelineModel& timeline, const ScriptArguments& of) {
    const int id = clipOf(timeline, of).id;
    timeline.selectClip(id);
    const int right = timeline.splitSelectedAt(of.whole("frame", 0));
    if (right < 0) {
        throw ScriptError{tr("Clip %1 does not reach over frame %2.").arg(id).arg(of.whole("frame"))};
    }
    return right;
}

void remove(TimelineModel& timeline, const ScriptArguments& of) {
    std::vector<int> ids = of.wholes("clips");
    std::sort(ids.begin(), ids.end());
    ids.erase(std::unique(ids.begin(), ids.end()), ids.end());
    for (const int id : ids) {
        const TimelineClip* clip = timeline.clipById(id);
        if (!clip || timeline.isTrackLocked(clip->trackId)) {
            throw ScriptError{(clip ? tr("The track of clip %1 is locked.") : tr("There is no clip %1.")).arg(id)};
        }
    }
    if (!ids.empty()) {
        timeline.setSelection(std::move(ids));
        timeline.removeSelection();
    }
}

void set(TimelineModel& timeline, const ScriptArguments& of) {
    const TimelineClip clip = clipOf(timeline, of);
    if (of.has("enabled")) {
        timeline.setClipDisabled(clip.id, !of.on("enabled"));
    }
    if (of.has("colour")) {
        timeline.setClipColour(clip.id, of.whole("colour", 0, 8));
    }
    if (of.has("speed")) {
        const double speed = of.number("speed");
        ClipRetime retime = clip.retime;
        retime.reverse = speed < 0.0;
        const double permille = std::round(std::abs(speed) * ClipRetime::Normal);
        if (permille < ClipRetime::Slowest || permille > ClipRetime::Fastest) {
            throw ScriptError{tr("\"speed\" must lie between 0.01 and 100, below 0 backwards.")};
        }
        retime.speedPermille = static_cast<int>(permille);
        if (retime != clip.retime && !timeline.setClipRetime(clip.id, retime)) {
            throw ScriptError{tr("The speed of clip %1 cannot be changed.").arg(clip.id)};
        }
    }
    const int length = timeline.clipById(clip.id)->durationFrames;
    if (of.has("fades")) {
        const std::vector<int> fades = of.wholes("fades", 0);
        if (fades.size() != 2 || fades[0] + fades[1] > length) {
            throw ScriptError{tr("\"fades\" are two lengths that fit into the clip.")};
        }
        timeline.setClipFades(clip.id, fades[0], fades[1]);
    }
    if (of.has("transition")) {
        const QJsonObject wanted = of.value("transition").toObject();
        const ScriptArguments transition(wanted);
        const int frames = transition.whole("frames", 0);
        const std::string id = transition.text("kind", QStringLiteral("crossDissolve")).toStdString();
        const TransitionKind kind = transitionKindFromId(id);
        if (transitionKindId(kind) != id) {
            throw ScriptError{tr("There is no transition \"%1\".").arg(QString::fromStdString(id))};
        }
        if (const int most = timeline.maximumTransition(clip.id); frames > most) {
            throw ScriptError{tr("Only %1 frames fit there: a transition needs pictures beyond the cut on both sides.").arg(most)};
        }
        timeline.setClipTransition(clip.id, TransitionStyle{kind}, frames);
    }
}

void mark(TimelineModel& timeline, const ScriptArguments& of) {
    std::vector<ClipMarker> markers = timeline.markers();
    ClipMarker marker;
    marker.sourceFrame = of.whole("frame", 0);
    marker.frames = of.whole("frames", 1, ScriptArguments::MaximumFrame, 1);
    marker.label = of.text("label", {}).toStdString();
    marker.colour = of.whole("colour", 0, 8, 0);
    markers.push_back(std::move(marker));
    timeline.setMarkers(std::move(markers));
}

void unmark(TimelineModel& timeline, const ScriptArguments& of) {
    std::vector<ClipMarker> markers = timeline.markers();
    const int frame = of.whole("frame", 0);
    const auto gone = std::remove_if(markers.begin(), markers.end(), [frame](const ClipMarker& marker) { return marker.sourceFrame == frame; });
    if (gone == markers.end()) {
        throw ScriptError{tr("There is no marker at frame %1.").arg(frame)};
    }
    markers.erase(gone, markers.end());
    timeline.setMarkers(std::move(markers));
}

QJsonValue apply(TimelineModel& timeline, const ScriptArguments& of, const TimelineScript::Sources& sources) {
    const QString what = of.text("do");
    if (what == QLatin1String("add")) {
        return add(timeline, of, sources);
    }
    if (what == QLatin1String("split")) {
        return split(timeline, of);
    }
    static constexpr struct {
        const char* name;
        void (*run)(TimelineModel&, const ScriptArguments&);
    } Edits[] = {{"move", move}, {"trim", trim}, {"remove", remove}, {"set", set}, {"mark", mark}, {"unmark", unmark}};
    for (const auto& each : Edits) {
        if (what == QLatin1String(each.name)) {
            each.run(timeline, of);
            return true;
        }
    }
    throw ScriptError{tr("There is no edit \"%1\".").arg(what)};
}

} // namespace

int TimelineScript::trackOf(const TimelineModel& timeline, const QJsonValue& track) {
    for (const TimelineTrack& each : timeline.tracks()) {
        const QString place = (each.type == TimelineTrackType::Video ? QLatin1Char('V') : QLatin1Char('A')) + QString::number(timeline.trackPosition(each.id) + 1);
        if (track.isString() ? track.toString() == QString::fromStdString(each.name) || track.toString() == place : track.toInt(-1) == each.id) {
            return each.id;
        }
    }
    throw ScriptError{tr("There is no track %1.").arg(track.toVariant().toString())};
}

QJsonObject TimelineScript::describe(const TimelineModel& timeline) {
    const auto text = [](const std::string& value) { return QString::fromStdString(value); };
    QJsonArray tracks;
    for (const TimelineTrack& track : timeline.tracks()) {
        tracks.append(QJsonObject{{QStringLiteral("id"), track.id},
                                  {QStringLiteral("name"), text(track.name)},
                                  {QStringLiteral("type"), track.type == TimelineTrackType::Video ? QStringLiteral("video") : QStringLiteral("audio")},
                                  {QStringLiteral("locked"), track.locked},
                                  {QStringLiteral("muted"), track.muted},
                                  {QStringLiteral("solo"), track.solo}});
    }
    std::vector<const TimelineClip*> order;
    for (const TimelineClip& clip : timeline.clips()) {
        order.push_back(&clip);
    }
    std::sort(order.begin(), order.end(), [](const TimelineClip* a, const TimelineClip* b) {
        return a->startFrame != b->startFrame ? a->startFrame < b->startFrame : a->id < b->id;
    });
    QJsonArray clips;
    for (const TimelineClip* clip : order) {
        clips.append(QJsonObject{{QStringLiteral("id"), clip->id},
                                 {QStringLiteral("name"), isCompositionSource(clip->sourcePath) ? tr("Composition") : MediaAddress::displayName(text(clip->sourcePath))},
                                 {QStringLiteral("media"), text(clip->sourcePath)},
                                 {QStringLiteral("track"), text(timeline.trackById(clip->trackId)->name)},
                                 {QStringLiteral("start"), clip->startFrame},
                                 {QStringLiteral("duration"), clip->durationFrames},
                                 {QStringLiteral("source_start"), clip->sourceStartFrame},
                                 {QStringLiteral("link"), clip->linkGroupId},
                                 {QStringLiteral("enabled"), !clip->disabled},
                                 {QStringLiteral("colour"), clip->colour},
                                 {QStringLiteral("speed"), clip->retime.factor()},
                                 {QStringLiteral("fades"), QJsonArray{clip->fadeInFrames, clip->fadeOutFrames}},
                                 {QStringLiteral("transition"), clip->transitionFrames}});
    }
    QJsonArray markers;
    for (const ClipMarker& marker : timeline.markers()) {
        markers.append(QJsonObject{{QStringLiteral("frame"), static_cast<double>(marker.sourceFrame)},
                                   {QStringLiteral("frames"), static_cast<double>(marker.frames)},
                                   {QStringLiteral("label"), text(marker.label)},
                                   {QStringLiteral("colour"), marker.colour}});
    }
    return {{QStringLiteral("frames"), timeline.totalFrames()}, {QStringLiteral("playhead"), timeline.playheadFrame()},
            {QStringLiteral("tracks"), tracks},                 {QStringLiteral("clips"), clips},
            {QStringLiteral("markers"), markers}};
}

QJsonArray TimelineScript::edit(TimelineModel& timeline, const QJsonArray& edits, const Sources& sources) {
    const std::vector<int> selection = timeline.selection();
    QJsonArray results;
    for (const QJsonValue& each : edits) {
        const QJsonObject values = each.toObject();
        results.append(apply(timeline, ScriptArguments(values, &results), sources));
    }
    timeline.setSelection(selection); // splitting and removing chose others
    return results;
}
