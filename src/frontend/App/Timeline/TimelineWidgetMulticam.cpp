// TimelineWidget: clips that show an angle of a multicam group.

#include "TimelineWidget.h"

#include "App/Multicam/MulticamGroup.h"

#include <algorithm>

TimelineModel::Angle TimelineWidget::angleOf(const MulticamGroup& group, int index) const {
    TimelineModel::Angle angle;
    if (index < 0 || index >= static_cast<int>(group.angles.size())) {
        return angle;
    }
    const MulticamAngle& of = group.angles[static_cast<std::size_t>(index)];
    const auto media = mediaAssets_.constFind(of.path);
    if (media == mediaAssets_.cend()) {
        return angle;
    }
    angle.sourcePath = of.path.toStdString();
    // The nearest frame: at most half a frame beside the time that was found.
    angle.offset = static_cast<int>(model_.frameRate().nearestFrame(RationalTime::fromMicroseconds(of.offsetUs)));
    angle.sourceRate = media->sourceRate;
    angle.sourceFrameCount = media->sourceFrameCount;
    angle.duration = mediaDurationFrames(*media);
    return angle;
}

TimelineWidget::MulticamClip TimelineWidget::multicamClipAtPlayhead(const MulticamGroups& groups) const {
    const FrameRate& rate = model_.frameRate();
    for (const TimelineClip* clip : model_.videoStackAt(model_.playheadFrame())) {
        MulticamRef of = clip->multicam;
        if (of.group == 0) {
            const QString path = QString::fromStdString(clip->sourcePath);
            if (const MulticamGroup* group = groups.holding(path)) {
                of = {group->id, angleOf(*group, group->angleOf(path)).offset};
            }
        }
        if (of.group != 0 && groups.find(of.group)) {
            return {clip, of, (rate.timeOfFrame(of.offset) + clip->sourceTimeAt(model_.playheadFrame(), rate)).toMicroseconds()};
        }
    }
    return {};
}

bool TimelineWidget::placeMulticam(const MulticamGroup& group) {
    // As long as its first angle with a picture; the sound of the chosen one
    // lies below, as far as it goes along.
    int first = 0;
    const auto pictured = [this, &group](int index) { return isVideoMedia(group.angles[static_cast<std::size_t>(index)].path); };
    while (first < static_cast<int>(group.angles.size()) && !pictured(first)) {
        ++first;
    }
    const TimelineModel::Angle picture = angleOf(group, first);
    if (picture.duration <= 0) {
        notifyStatus(tr("No angle of this group has a picture."));
        return false;
    }
    ClipSet clips;
    clips.project = projectKey_;
    clips.rate = model_.frameRate();
    const SourcePatch patch = sourcePatch();
    clips.tracks = {{TimelineTrackType::Video, patch.video}};
    const auto add = [&clips, &group](const TimelineModel::Angle& angle, int track, int from, int to) {
        TimelineClip clip;
        clip.id = static_cast<int>(clips.clips.size()) + 1;
        clip.trackId = track;
        clip.sourcePath = angle.sourcePath;
        clip.sourceRate = angle.sourceRate;
        clip.sourceFrameCount = angle.sourceFrameCount;
        clip.multicam = {group.id, angle.offset};
        clip.linkGroupId = 1;
        clip.startFrame = from;
        clip.durationFrames = to - from;
        clips.clips.push_back(std::move(clip));
    };
    add(picture, 0, 0, picture.duration);
    const auto soundMedia = mediaAssets_.constFind(group.angles[static_cast<std::size_t>(group.sound)].path);
    const TimelineModel::Angle sound = angleOf(group, group.sound);
    if (soundMedia != mediaAssets_.cend() && soundMedia->audioStreams > 0 && sound.duration > 0) {
        // Both in the time of the group, then against the start of the picture.
        const int from = std::max(picture.offset, sound.offset);
        const int to = std::min(picture.offset + picture.duration, sound.offset + sound.duration);
        if (from < to) {
            clips.tracks.push_back({TimelineTrackType::Audio, patch.audio});
            add(sound, 1, from - picture.offset, to - picture.offset);
            clips.clips.back().sourceStartFrame = from - sound.offset;
        }
    }
    stopPlayback();
    return placeClips(std::move(clips), SourceEdit::Overwrite, model_.playheadFrame(), tr("Add Multicam"));
}

void TimelineWidget::shiftAngle(const MulticamClip& at, const QString& path, int frames) {
    stopPlayback();
    finishEdit();
    if (at.clip) {
        model_.joinMulticam(at.clip->id, at.of);
    }
    const TimelineModel::AngleShift result = model_.shiftAngle(at.of.group, path.toStdString(), frames);
    if (result.shifted > 0) {
        refreshTimeline();
        notifyFrameChanged();
        notifyProjectChanged(tr("Shift Angle"), true);
    }
    notifyStatus(result.stuck > 0 ? tr("%n clip(s) could not follow: the recording ends there, or the track is locked.", nullptr, result.stuck)
                                  : tr("Angle shifted by %1 frames.").arg(frames));
}

bool TimelineWidget::switchAngle(const MulticamClip& at, const MulticamGroup& group, int index, bool wholeClip) {
    const TimelineClip* clip = at.clip;
    if (!clip || at.of.group != group.id) {
        notifyStatus(tr("There is no multicam clip at the playhead."));
        return false;
    }
    const TimelineModel::Angle angle = angleOf(group, index);
    if (angle.sourcePath.empty() || !isVideoMedia(group.angles[static_cast<std::size_t>(index)].path)) {
        notifyStatus(tr("This angle has no picture."));
        return false;
    }
    if (clip->sourcePath == angle.sourcePath) {
        return true;
    }
    if (isDragging()) {
        return false; // the edit in hand comes first
    }
    // The playback goes on: neither its clock nor the sound is touched.
    const int id = clip->id;
    const int from = wholeClip ? clip->startFrame : model_.playheadFrame();
    model_.joinMulticam(id, at.of); // means nothing by itself, also if the switch is refused
    switch (model_.switchAngle(id, from, angle)) {
    case TimelineModel::AngleProblem::None: break;
    case TimelineModel::AngleProblem::Locked: notifyStatus(tr("The track is locked.")); return false;
    case TimelineModel::AngleProblem::Retimed: notifyStatus(tr("A clip with another speed keeps its angle.")); return false;
    case TimelineModel::AngleProblem::NotRecording: notifyStatus(tr("Angle %1 was not recording here.").arg(index + 1)); return false;
    }
    refreshTimeline();
    notifyFrameChanged();
    notifyProjectChanged(wholeClip ? tr("Switch Angle") : tr("Cut to Angle"));
    notifyStatus(tr("Angle %1").arg(index + 1));
    return true;
}
