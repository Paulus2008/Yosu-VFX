#include "ClipSet.h"

#include "TimelineEffectRules.h"
#include "TimelineModelEdit.h"

#include "backend/Effects/Grading/ColorGrade.h"
#include "backend/Effects/Stack/EffectStack.h"

#include <algorithm>
#include <map>
#include <utility>

int ClipSet::frames() const noexcept {
    int end = 0;
    for (const TimelineClip& clip : clips) {
        end = std::max(end, clip.endFrame());
    }
    return end;
}

ClipSet ClipSet::at(const FrameRate& target) const {
    ClipSet result = *this;
    if (target == rate) {
        return result;
    }
    result.rate = target;
    for (TimelineClip& clip : result.clips) {
        rescaleClip(clip, rate, target);
        if (clip.effects) {
            clip.effects = std::make_shared<const EffectStack>(clip.effects->rescaled(rate, target));
        }
        if (clip.grade && clip.grade->isAnimated()) {
            clip.grade = std::make_shared<const ColorGrade>(clip.grade->rescaled(rate, target));
        }
    }
    return result;
}

ClipSet copyClips(const TimelineModel& timeline, const std::vector<int>& ids) {
    ClipSet set;
    set.rate = timeline.frameRate();
    std::map<int, int> trackOf; // of the timeline -> of the set
    int first = 0;
    for (const int id : ids) {
        const TimelineClip* clip = timeline.clipById(id);
        if (!clip) {
            continue;
        }
        const auto [track, fresh] = trackOf.try_emplace(clip->trackId, static_cast<int>(set.tracks.size()));
        if (fresh) {
            set.tracks.push_back({timeline.isVideoClip(*clip) ? TimelineTrackType::Video : TimelineTrackType::Audio,
                                  timeline.trackPosition(clip->trackId)});
        }
        first = set.clips.empty() ? clip->startFrame : std::min(first, clip->startFrame);
        TimelineClip copy = *clip;
        copy.trackId = track->second;
        copy.retimeOrigin.reset();
        const TimelineClip* previous = timeline.previousAdjacentClip(*clip);
        if (!previous || !std::binary_search(ids.begin(), ids.end(), previous->id)) {
            copy.transitionFrames = 0;
        }
        set.clips.push_back(std::move(copy));
    }
    for (TimelineClip& clip : set.clips) {
        clip.startFrame -= first;
    }
    return set;
}

bool TimelineModel::hasRoomFor(const ClipSet& set, int frame) const {
    const ClipSet clips = set.at(frameRate_);
    return std::all_of(clips.clips.begin(), clips.clips.end(), [&](const TimelineClip& clip) {
        const ClipSet::Track& at = clips.tracks[static_cast<std::size_t>(clip.trackId)];
        const TimelineTrack* track = trackAt(at.type, at.position);
        return !track || lanes().isFree(*lanes_.laneOf(track->id), frame + clip.startFrame, frame + clip.endFrame());
    });
}

EditResult TimelineModel::pasteClips(const ClipSet& set, SourceEdit edit, int frame) {
    if (set.empty() || frame < 0) {
        return {EditProblem::NothingToPlace};
    }
    for (const ClipSet::Track& each : set.tracks) {
        if (const TimelineTrack* track = trackAt(each.type, each.position); track && track->locked) {
            return {EditProblem::TrackLocked};
        }
    }
    ClipSet fresh = set.at(frameRate_);
    const int duration = fresh.frames();
    const Edit change(*this);
    std::vector<int> trackIds;
    for (const ClipSet::Track& each : fresh.tracks) {
        ensureTracks(each.type, each.position + 1);
        trackIds.push_back(trackAt(each.type, each.position)->id);
    }
    std::map<int, int> groups;
    std::vector<std::pair<int, int>> ends; // track, end: what follows there has another neighbour now
    std::vector<TrackRange> ranges;
    std::vector<int> ids;
    int primary = -1;
    int topPosition = 0;
    for (TimelineClip& clip : fresh.clips) {
        const ClipSet::Track& track = fresh.tracks[static_cast<std::size_t>(clip.trackId)];
        clip.id = nextClipId_++;
        clip.startFrame += frame;
        // Of the clips at the front the topmost picture is what one works on.
        const int position = (track.type == TimelineTrackType::Video ? 0 : 10000) + track.position;
        if (clip.startFrame == frame && (primary < 0 || position < topPosition)) {
            primary = clip.id;
            topPosition = position;
        }
        clip.trackId = trackIds[static_cast<std::size_t>(clip.trackId)];
        if (clip.linkGroupId > 0) {
            const auto [group, added] = groups.try_emplace(clip.linkGroupId, nextLinkGroupId_);
            nextLinkGroupId_ += added ? 1 : 0;
            clip.linkGroupId = group->second;
        }
        ids.push_back(clip.id);
        ends.emplace_back(clip.trackId, clip.endFrame());
        ranges.push_back({clip.trackId, clip.startFrame, clip.endFrame()});
    }
    if (edit == SourceEdit::Insert) {
        openGap(frame, duration);
    } else {
        clearRanges(std::move(ranges));
    }
    std::sort(ends.begin(), ends.end());
    for (TimelineClip& clip : clips_) {
        if (clip.transitionFrames > 0 && std::binary_search(ends.begin(), ends.end(), std::pair(clip.trackId, clip.startFrame))) {
            clip.transitionFrames = 0;
        }
    }
    clips_.insert(clips_.end(), std::make_move_iterator(fresh.clips.begin()), std::make_move_iterator(fresh.clips.end()));
    setSelection(std::move(ids), primary);
    return {EditProblem::None, primary, frame + duration, {frame, edit == SourceEdit::Insert ? duration : 0}};
}

int TimelineModel::pasteAttributes(const std::vector<int>& ids, const ClipSet& set, const ClipAttributes& which) {
    const ClipSet from = set.at(frameRate_);
    // Pictures take them from the first picture, sounds from the first sound.
    const auto firstOf = [&from](TimelineTrackType type) {
        return std::find_if(from.clips.begin(), from.clips.end(), [&](const TimelineClip& clip) {
            return from.tracks[static_cast<std::size_t>(clip.trackId)].type == type;
        });
    };
    const auto picture = firstOf(TimelineTrackType::Video);
    const auto sound = firstOf(TimelineTrackType::Audio);
    int changed = 0;
    for (const int id : ids) {
        TimelineClip* clip = editableClipById(id);
        const auto source = clip && isVideoClip(*clip) ? picture : sound;
        if (!clip || source == from.clips.end()) {
            continue;
        }
        if (which.look) {
            clip->look = source->look;
        }
        if (which.effects) {
            clip->effects = source->effects;
        }
        if (which.grade) {
            clip->grade = source->grade;
        }
        if (which.fades) {
            // Not where a transition sits; no longer than there is room.
            const bool in = TimelineEffectRules::transitionFramesInside(*this, *clip, ClipEdge::Start) == 0;
            const bool out = TimelineEffectRules::transitionFramesInside(*this, *clip, ClipEdge::End) == 0;
            const int length = clip->durationFrames;
            clip->fadeInFrames = in ? std::min(source->fadeInFrames, length) : clip->fadeInFrames;
            clip->fadeOutFrames = out ? std::min(source->fadeOutFrames, length - clip->fadeInFrames) : clip->fadeOutFrames;
            clip->fadeIn = in ? source->fadeIn : clip->fadeIn;
            clip->fadeOut = out ? source->fadeOut : clip->fadeOut;
        }
        ++changed;
    }
    return changed;
}
