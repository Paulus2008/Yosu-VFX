// TimelineModel: the speed of a clip.

#include "ClipRetimeOrigin.h"
#include "TimelineModelEdit.h"

#include "backend/Effects/Grading/ColorGrade.h"
#include "backend/Effects/Stack/EffectStack.h"

#include <algorithm>
#include <cstdlib>
#include <limits>
#include <utility>

namespace {

// Frames of a base -> frames of the clip at its new speed.
struct FrameMove {
    ClipRetimeOrigin::Base base;
    ClipRetime retime;
    std::int64_t start = 0; // where the first (backwards: last) frame of the base lies now

    bool turned() const noexcept { return retime.reverse != base.retime.reverse; }
    std::int64_t operator()(std::int64_t frame) const {
        const std::int64_t local = turned() ? base.start + base.frames - 1 - frame : frame - base.start;
        return start + scaled(local);
    }
    std::int64_t scaled(std::int64_t count) const {
        return RationalTime(count * base.retime.speedPermille, retime.speedPermille).roundScaled(1);
    }
};

// The part as it was before, or as it is now if somebody changed it since.
template<typename T>
ClipRetimeOrigin::Part<T> partOf(const ClipRetimeOrigin::Part<T>* before, const T& now, const ClipRetimeOrigin::Base& base) {
    return before && before->made == now ? *before : ClipRetimeOrigin::Part<T>{base, now, now};
}

} // namespace

bool TimelineModel::setClipRetime(int id, const ClipRetime& wanted) {
    TimelineClip* clip = editableClipById(id);
    ClipRetime retime = wanted;
    retime.speedPermille = std::clamp(retime.speedPermille, ClipRetime::Slowest, ClipRetime::Fastest);
    if (!clip || !isVideoClip(*clip) || retime == clip->retime || (retime.reverse && clip->sourceFrameCount <= 0)) {
        return false;
    }
    const Edit edit(*this);
    const ClipRetime before = std::exchange(clip->retime, retime);
    if (retime.speedPermille == before.speedPermille && retime.reverse == before.reverse) {
        return true; // another interpolation
    }

    const ClipRetimeOrigin* known = clip->retimeOrigin.get();
    const ClipRetimeOrigin::Base now{before, clip->sourceStartFrame, clip->durationFrames};
    auto origin = std::make_shared<ClipRetimeOrigin>();
    origin->place = partOf(known ? &known->place : nullptr, {clip->sourceStartFrame, clip->durationFrames}, now);
    origin->look = partOf(known ? &known->look : nullptr, clip->look, now);
    origin->effects = partOf(known ? &known->effects : nullptr, clip->effects, now);
    origin->grade = partOf(known ? &known->grade : nullptr, clip->grade, now);
    origin->markers = partOf(known ? &known->markers : nullptr, clip->markers, now);

    // The stretch of the source a base shows, and where that lies now.
    const RationalTime step = frameRate_.frameDuration();
    const RationalTime length = clip->sourceLength();
    const int available = availableFrames(*clip);
    const auto moveOf = [&](const ClipRetimeOrigin::Base& base) {
        FrameMove move{base, retime, 0};
        const std::int64_t frame = move.turned() ? base.start + base.frames - 1 : base.start;
        const RationalTime first = base.retime.sourceTime(frameRate_.timeOfFrame(frame), step, length);
        move.start = std::clamp<std::int64_t>(frameRate_.nearestFrame(retime.retimedTime(first, step, length)), 0,
                                              std::max(0, available - 1));
        return move;
    };

    // Its place: as long as before, unless the source or the next clip ends it.
    const int trackId = clip->trackId;
    const int from = clip->startFrame;
    const TimelineLanes::Lane& lane = *lanes().laneOf(trackId);
    const int following = lanes_.firstStartingAt(lane, from + 1);
    const int room = following < lane.end() ? lanes_.start(following) - from : std::numeric_limits<int>::max();
    clip = mutableClipById(id);
    const FrameMove place = moveOf(origin->place.base);
    clip->sourceStartFrame = static_cast<int>(place.start);
    clip->durationFrames = static_cast<int>(std::min<std::int64_t>(
        {std::max<std::int64_t>(1, place.scaled(origin->place.was.frames)), available - clip->sourceStartFrame, room}));

    // Keys and markers stay on their pictures.
    clip->effects = origin->effects.was;
    if (clip->effects && clip->effects->isAnimated()) {
        clip->effects = std::make_shared<const EffectStack>(clip->effects->withKeysMoved(moveOf(origin->effects.base)));
    }
    clip->grade = origin->grade.was;
    if (clip->grade && clip->grade->isAnimated()) {
        const FrameMove move = moveOf(origin->grade.base);
        clip->grade = std::make_shared<const ColorGrade>(clip->grade->withKeysMoved(move));
    }
    clip->look = origin->look.was;
    if (clip->look && !clip->look->animation.isEmpty()) {
        auto look = std::make_shared<EffectInstance>(*clip->look);
        look->animation.moveKeys(moveOf(origin->look.base));
        clip->look = std::move(look);
    }
    clip->markers = origin->markers.was;
    const FrameMove marked = moveOf(origin->markers.base);
    for (ClipMarker& marker : clip->markers) {
        const std::int64_t start = marked(marker.sourceFrame);
        const std::int64_t end = marked(marker.sourceFrame + marker.frames - 1);
        marker.sourceFrame = std::min(start, end);
        marker.frames = std::abs(end - start) + 1;
    }
    std::sort(clip->markers.begin(), clip->markers.end(),
              [](const ClipMarker& a, const ClipMarker& b) { return a.sourceFrame < b.sourceFrame; });
    origin->place.made = {clip->sourceStartFrame, clip->durationFrames};
    origin->look.made = clip->look;
    origin->effects.made = clip->effects;
    origin->grade.made = clip->grade;
    origin->markers.made = clip->markers;
    clip->retimeOrigin = std::move(origin);

    if (const int group = std::exchange(clip->linkGroupId, 0); group > 0) {
        std::vector<TimelineClip*> others;
        for (TimelineClip& each : clips_) {
            if (each.linkGroupId == group) {
                others.push_back(&each);
            }
        }
        if (others.size() == 1) {
            others.front()->linkGroupId = 0;
        }
    }
    return true;
}
