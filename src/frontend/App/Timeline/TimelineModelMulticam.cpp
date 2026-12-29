// TimelineModel: clips that show an angle of a multicam group.

#include "TimelineModelEdit.h"

#include "backend/Effects/Grading/ColorGrade.h"
#include "backend/Effects/Stack/EffectStack.h"

#include <utility>

void TimelineModel::joinMulticam(int id, const MulticamRef& of) {
    const TimelineClip* clip = clipById(id);
    if (!clip || clip->multicam.group != 0) {
        return;
    }
    const Edit edit(*this);
    const std::string file = clip->sourcePath;
    const int link = clip->linkGroupId;
    for (TimelineClip& each : clips_) {
        if (each.id == id || (link > 0 && each.linkGroupId == link && each.multicam.group == 0 && each.sourcePath == file)) {
            each.multicam = of;
        }
    }
}

TimelineModel::AngleProblem TimelineModel::switchAngle(int id, int frame, const Angle& angle) {
    const TimelineClip* clip = editableClipById(id);
    if (!clip) {
        return AngleProblem::Locked;
    }
    if (!clip->retime.isNeutral()) {
        return AngleProblem::Retimed;
    }
    const long long shown = static_cast<long long>(clip->materialFrame()) + frame - clip->startFrame - angle.offset;
    if (clip->multicam.group == 0 || frame < clip->startFrame || frame >= clip->endFrame() || shown < 0 || shown >= angle.duration) {
        return AngleProblem::NotRecording;
    }
    const Edit edit(*this);
    const long long until = frame + angle.duration - shown;
    const int end = clip->endFrame();
    int part = id;
    if (frame > clip->startFrame) {
        part = splitClip(id, frame);
    }
    if (until < end) {
        splitClip(part, static_cast<int>(until));
    }
    setAngle(*mutableClipById(part), angle);
    selectOnly(part);
    return AngleProblem::None;
}

TimelineModel::AngleShift TimelineModel::shiftAngle(int group, const std::string& sourcePath, int frames) {
    AngleShift result;
    const Edit edit(*this);
    for (TimelineClip& clip : clips_) {
        if (clip.multicam.group != group || clip.sourcePath != sourcePath) {
            continue;
        }
        const long long start = static_cast<long long>(clip.sourceStartFrame) - frames;
        if (start < 0 || start + clip.durationFrames > availableFrames(clip) || isTrackLocked(clip.trackId)) {
            ++result.stuck;
            continue;
        }
        clip.sourceStartFrame = static_cast<int>(start);
        clip.multicam.offset += frames;
        ++result.shifted;
    }
    return result;
}

void TimelineModel::setAngle(TimelineClip& of, const Angle& angle) {
    TimelineClip* const clip = &of;
    const long long start = static_cast<long long>(clip->materialFrame()) - angle.offset;
    // Keys and markers stay where they are on the timeline.
    if (const long long distance = start - clip->sourceStartFrame; distance != 0) {
        const auto move = [distance](std::int64_t frame) { return frame + distance; };
        for (ClipMarker& marker : clip->markers) {
            marker.sourceFrame = move(marker.sourceFrame);
        }
        if (clip->effects && clip->effects->isAnimated()) {
            clip->effects = std::make_shared<const EffectStack>(clip->effects->withKeysMoved(move));
        }
        if (clip->grade && clip->grade->isAnimated()) {
            clip->grade = std::make_shared<const ColorGrade>(clip->grade->withKeysMoved(move));
        }
        if (clip->look && !clip->look->animation.isEmpty()) {
            auto look = std::make_shared<EffectInstance>(*clip->look);
            look->animation.moveKeys(move);
            clip->look = std::move(look);
        }
    }
    clip->sourcePath = angle.sourcePath;
    clip->sourceStartFrame = static_cast<int>(start);
    clip->multicam.offset = angle.offset;
    clip->sourceRate = angle.sourceRate;
    clip->sourceFrameCount = angle.sourceFrameCount;
    clip->retimeOrigin.reset();
}
