#include "TimelineExchange.h"

#include "backend/Effects/Catalog/ClipLook.h"
#include "backend/Effects/Stack/EffectStack.h"
#include "backend/ImageIO/MediaAddress.h"

#include <QCoreApplication>

#include <algorithm>
#include <limits>

namespace {

RationalTime divided(const RationalTime& time, int permille) {
    const RationalTime product = time * ClipRetime::Normal;
    return {product.num, product.den * permille};
}

ExchangeMarker markerOf(const ClipMarker& marker, std::int64_t zero) {
    return {marker.sourceFrame - zero, marker.frames, QString::fromStdString(marker.label), marker.colour};
}

ClipMarker markerOf(const ExchangeMarker& marker, std::int64_t zero) {
    ClipMarker result;
    result.sourceFrame = marker.frame + zero;
    result.frames = marker.frames;
    result.label = marker.label.toStdString();
    result.colour = marker.colour;
    return result;
}

QString idOf(TransitionKind kind) {
    const std::string_view id = transitionKindId(kind);
    return QString::fromLatin1(id.data(), static_cast<qsizetype>(id.size()));
}

} // namespace

ExchangeTimeline TimelineExchange::fromRecord(const TimelineRecord& record, const QString& name, const Originals& media, bool whole) {
    const TimelineModel& model = record.model;
    ExchangeTimeline result;
    result.name = name;
    result.rate = model.frameRate();
    result.dropFrame = record.settings.dropFrame && usesDropFrame(result.rate);
    result.start = TimecodeCount::of(result.rate, result.dropFrame, record.settings.startTimecode).start;
    result.size = record.settings.resolution;
    QHash<int, int> places;
    for (const TimelineTrack& track : model.tracks()) {
        places.insert(track.id, static_cast<int>(result.tracks.size()));
        result.tracks.push_back({QString::fromStdString(track.customName), track.type == TimelineTrackType::Audio, track.muted, track.id});
    }
    if (whole) {
        result.native = {{QStringLiteral("editing"), TimelineJson::editing(model, record.targets)},
                         {QStringLiteral("timeline"), record.settings.toJson()},
                         {QStringLiteral("processing"), record.processing.toJson()}};
    }
    result.clips.reserve(model.clips().size());
    for (const TimelineClip& clip : model.clips()) {
        const QString path = QString::fromStdString(clip.sourcePath);
        const bool video = model.isVideoClip(clip);
        if (isCompositionSource(clip.sourcePath) && !whole) {
            result.note(QCoreApplication::translate("Conform", "Composition clips (titles, generators) have no file: they are offline elsewhere."));
        }
        ExchangeClip out;
        out.track = places.value(clip.trackId);
        out.start = clip.startFrame;
        out.frames = clip.durationFrames;
        out.file = isCompositionSource(clip.sourcePath) ? QString() : path;
        out.name = out.file.isEmpty() ? QStringLiteral("Composition") : MediaAddress::displayName(path);
        out.sourceRate = clip.sourceRate;
        out.sourceFrames = clip.sourceFrameCount;
        if (const auto facts = media.constFind(path); facts != media.cend()) {
            out.reel = facts->reel;
            if (facts->start && clip.sourceRate.isValid()) {
                out.fileStart = Conform::relabel(*facts->start, facts->rate, clip.sourceRate);
            }
        }
        if (!out.fileStart && clip.sourceRate.isValid()) {
            out.fileStart = 0;
        }
        out.speedPermille = clip.retime.speedPermille;
        out.reverse = clip.retime.reverse;
        // The stretch it shows, from its low end.
        const RationalTime from = clip.retime.sourceTime(result.rate.timeOfFrame(clip.sourceStartFrame), RationalTime(), clip.sourceLength());
        out.in = out.reverse ? from - out.shown(result.rate) : from;
        out.link = clip.linkGroupId;
        out.disabled = clip.disabled;
        out.colour = clip.colour;
        if (!video && clip.look) {
            out.gainDb = clip.look->valuesAt(clip.sourceStartFrame)[ClipLook::Volume];
        }
        if (const TransitionWindow window = model.transitionWindow(clip); window.frames > 0) {
            out.transition = Conform::transitionAt(idOf(clip.transition.kind), window.start, window.frames, clip.startFrame);
        }
        out.fadeIn = clip.fadeInFrames;
        out.fadeOut = clip.fadeOutFrames;
        for (const ClipMarker& marker : clip.markers) {
            const std::int64_t at = marker.sourceFrame - clip.sourceStartFrame;
            if (marker.ownerNode == 0 && at >= 0 && at < clip.durationFrames) {
                out.markers.push_back(markerOf(marker, clip.sourceStartFrame));
            }
        }
        if (whole) {
            out.native = TimelineJson::fromClip(clip);
        }
        result.clips.push_back(std::move(out));
    }
    for (const ClipMarker& marker : model.markers()) {
        result.markers.push_back(markerOf(marker, 0));
    }
    result.tidy();
    return result;
}

TimelineRecord TimelineExchange::toRecord(const ExchangeTimeline& timeline, const std::vector<MediaMatcher::Original>& chosen, const TimelineSettings& base) {
    TimelineRecord record;
    record.settings = timeline.native.contains(QStringLiteral("timeline")) ? TimelineSettings::fromJson(timeline.native.value(QStringLiteral("timeline")).toObject()) : base;
    record.settings.frameRate = timeline.rate;
    record.settings.dropFrame = timeline.dropFrame;
    record.settings.startTimecode = TimecodeCount{timeline.rate, timeline.dropFrame && usesDropFrame(timeline.rate), 0}.at(timeline.start);
    if (timeline.size.width() >= TimelineSettings::MinimumDimension && timeline.size.height() >= TimelineSettings::MinimumDimension &&
        timeline.size.width() <= TimelineSettings::MaximumDimension && timeline.size.height() <= TimelineSettings::MaximumDimension) {
        record.settings.resolution = timeline.size;
    }
    if (const QJsonObject processing = timeline.native.value(QStringLiteral("processing")).toObject(); !processing.isEmpty()) {
        record.processing = TimelineProcessing::fromJson(processing);
    }

    // Tracks of this program keep their number: the mix knows them by it.
    TimelineTracks tracks;
    int next = 1;
    for (const ExchangeTrack& each : timeline.tracks) {
        next = std::max(next, std::min(each.id, 1 << 20) + 1);
    }
    for (const ExchangeTrack& each : timeline.tracks) {
        TimelineTrack track;
        const bool known = each.id > 0 && each.id <= 1 << 20 && std::none_of(tracks.begin(), tracks.end(), [&each](const TimelineTrack& other) { return other.id == each.id; });
        track.id = known ? each.id : next++;
        track.type = each.audio ? TimelineTrackType::Audio : TimelineTrackType::Video;
        track.customName = each.name.toStdString();
        track.muted = each.muted && !each.audio;
        tracks.push_back(std::move(track));
    }
    for (const TimelineTrackType type : {TimelineTrackType::Video, TimelineTrackType::Audio}) { // one of each at least
        if (std::none_of(tracks.begin(), tracks.end(), [type](const TimelineTrack& track) { return track.type == type; })) {
            TimelineTrack track;
            track.id = next++;
            track.type = type;
            tracks.push_back(std::move(track));
        }
    }

    std::vector<TimelineClip> clips;
    clips.reserve(timeline.clips.size());
    for (std::size_t index = 0; index < timeline.clips.size(); ++index) {
        const ExchangeClip& from = timeline.clips[index];
        const MediaMatcher::Original* original = index < chosen.size() && !chosen[index].path.isEmpty() ? &chosen[index] : nullptr;
        const bool audio = timeline.tracks[static_cast<std::size_t>(from.track)].audio;
        // What only this program knows, then what the list says.
        const std::optional<TimelineClip> native = from.native.isEmpty() ? std::nullopt : TimelineJson::toClip(from.native);
        TimelineClip clip = native.value_or(TimelineClip());
        clip.id = static_cast<int>(index) + 1;
        clip.trackId = tracks[static_cast<std::size_t>(from.track)].id;
        clip.startFrame = static_cast<int>(from.start);
        clip.durationFrames = static_cast<int>(from.frames);
        clip.linkGroupId = from.link;
        clip.disabled = from.disabled;
        clip.colour = from.colour;
        const bool composition = native && isCompositionSource(native->sourcePath);
        RationalTime in = from.in;
        if (original) {
            clip.sourcePath = original->path.toStdString();
            clip.sourceRate = original->rate;
            clip.sourceFrameCount = original->frames;
            in = MediaMatcher::startIn(from, *original);
        } else if (!composition) {
            clip.sourcePath = (from.file.isEmpty() ? from.name.isEmpty() ? QStringLiteral("offline") : from.name : from.file).toStdString();
            clip.sourceRate = from.sourceRate;
            clip.sourceFrameCount = from.sourceFrames;
            in = from.fileStart ? from.in : RationalTime(); // nothing says where in the file
        }
        clip.retime = {};
        const bool still = clip.sourceFrameCount == 0 || !clip.sourceRate.isValid();
        if (!audio) {
            clip.retime.speedPermille = from.speedPermille;
            clip.retime.reverse = from.reverse && !still; // backwards from which end?
            clip.retime.sampling = native ? native->retime.sampling : std::nullopt;
        }
        const RationalTime begin = clip.retime.reverse ? clip.sourceLength() - in - from.shown(timeline.rate) : in;
        const std::int64_t start = timeline.rate.nearestFrame(divided(begin, clip.retime.speedPermille));
        clip.sourceStartFrame = static_cast<int>(std::clamp<std::int64_t>(start, 0, std::numeric_limits<int>::max() / 2));
        if (!native && audio && from.gainDb != 0.0) {
            auto look = std::make_shared<EffectInstance>(ClipLook::blank(false));
            look->values[ClipLook::Volume] = static_cast<float>(from.gainDb);
            clip.look = std::move(look);
        }
        if (from.transition.frames() > 0) {
            const TransitionKind kind = transitionKindFromId(from.transition.kind.toStdString());
            clip.transition = native && native->transition.kind == kind ? native->transition : TransitionStyle(kind);
            clip.transition.alignment = from.transition.before == 0 ? TransitionAlignment::StartAtCut : from.transition.after == 0 ? TransitionAlignment::EndAtCut : TransitionAlignment::Center;
        }
        clip.transitionFrames = from.transition.frames();
        clip.fadeInFrames = from.fadeIn;
        clip.fadeOutFrames = from.fadeOut;
        clip.markers.erase(std::remove_if(clip.markers.begin(), clip.markers.end(), [](const ClipMarker& marker) { return marker.ownerNode == 0; }), clip.markers.end());
        for (const ExchangeMarker& marker : from.markers) {
            clip.markers.push_back(markerOf(marker, clip.sourceStartFrame));
        }
        std::sort(clip.markers.begin(), clip.markers.end(), [](const ClipMarker& a, const ClipMarker& b) { return a.sourceFrame < b.sourceFrame; });
        clips.push_back(std::move(clip));
    }
    // A cut whose transition does not lie on it the way this program has them
    // moves under it: what is seen stays the same.
    for (std::size_t index = 1; index < clips.size(); ++index) {
        const ExchangeTransition& transition = timeline.clips[index].transition;
        TimelineClip& clip = clips[index];
        TimelineClip& before = clips[index - 1];
        if (transition.frames() == 0 || before.trackId != clip.trackId || before.endFrame() != clip.startFrame) {
            continue;
        }
        const int distance = clip.transition.framesBefore(transition.frames()) - transition.before;
        if (distance != 0 && distance < clip.durationFrames && -distance < before.durationFrames && clip.sourceStartFrame + distance >= 0) {
            before.durationFrames += distance;
            clip.startFrame += distance;
            clip.durationFrames -= distance;
            clip.sourceStartFrame += distance;
        }
    }
    record.model = TimelineModel::of(std::move(clips), std::move(tracks), timeline.rate);
    std::vector<ClipMarker> markers;
    for (const ExchangeMarker& marker : timeline.markers) {
        markers.push_back(markerOf(marker, 0));
    }
    record.model.setMarkers(std::move(markers));
    const QJsonObject editing = timeline.native.value(QStringLiteral("editing")).toObject();
    if (editing.contains(QStringLiteral("captions"))) {
        record.model.setCaptions(CaptionTrack::fromJson(editing.value(QStringLiteral("captions")).toObject()));
    }
    if (const TimelineTrack* track = record.model.trackAt(TimelineTrackType::Video, record.model.trackCount(TimelineTrackType::Video) - 1)) {
        record.targets.video = track->id;
    }
    return record;
}
