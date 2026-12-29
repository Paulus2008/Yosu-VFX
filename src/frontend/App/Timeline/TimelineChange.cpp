#include "TimelineChange.h"

#include "TimelineModelEdit.h"

#include "backend/Effects/Grading/ColorGrade.h"
#include "backend/Effects/Stack/EffectStack.h"

#include <algorithm>
#include <unordered_set>
#include <utility>

namespace {

// Same object, or the same values; none and a neutral one are the same.
template<typename T>
bool sameShared(const std::shared_ptr<const T>& a, const std::shared_ptr<const T>& b) {
    static const T neutral;
    return a == b || (a ? *a : neutral) == (b ? *b : neutral);
}

TimelineChange::Place placeOf(const TimelineClip& clip) noexcept {
    return {clip.trackId, clip.startFrame, clip.durationFrames, clip.sourceStartFrame};
}

void setPlace(TimelineClip& clip, const TimelineChange::Place& place) noexcept {
    clip.trackId = place.trackId;
    clip.startFrame = place.start;
    clip.durationFrames = place.duration;
    clip.sourceStartFrame = place.sourceStart;
}

// Everything but the place.
bool sameContent(const TimelineClip& a, const TimelineClip& b) {
    return a.linkGroupId == b.linkGroupId && a.multicam == b.multicam && a.audioStream == b.audioStream && a.disabled == b.disabled && a.colour == b.colour && a.transition == b.transition &&
           a.transitionFrames == b.transitionFrames && a.fadeInFrames == b.fadeInFrames &&
           a.fadeOutFrames == b.fadeOutFrames && a.fadeIn == b.fadeIn && a.fadeOut == b.fadeOut && a.sourceFrameCount == b.sourceFrameCount &&
           a.sourceRate.num == b.sourceRate.num && a.sourceRate.den == b.sourceRate.den &&
           a.sourcePath == b.sourcePath && a.markers == b.markers && sameShared(a.effects, b.effects) &&
           sameShared(a.grade, b.grade) && a.retime == b.retime &&
           (a.look == b.look || (a.look && b.look && *a.look == *b.look));
}

std::unordered_set<int> idsOf(const std::vector<TimelineClip>& clips) {
    std::unordered_set<int> ids;
    ids.reserve(clips.size());
    for (const TimelineClip& clip : clips) {
        ids.insert(clip.id);
    }
    return ids;
}

std::size_t markerBytes(const std::vector<ClipMarker>& markers) noexcept {
    std::size_t bytes = markers.size() * sizeof(ClipMarker);
    for (const ClipMarker& marker : markers) {
        bytes += marker.label.size();
    }
    return bytes;
}

std::size_t captionBytes(const CaptionTrack& track) noexcept {
    std::size_t bytes = sizeof(CaptionTrack) + track.captions.size() * sizeof(Caption);
    for (const Caption& caption : track.captions) {
        bytes += static_cast<std::size_t>(caption.text.size()) * sizeof(QChar);
    }
    return bytes;
}

} // namespace

TimelineChange TimelineChange::between(const std::vector<TimelineClip>& before,
                                       const std::vector<TimelineClip>& after) {
    TimelineChange change;
    // Most edits keep the list; the ids are looked up only once it differs.
    std::optional<std::unordered_set<int>> idsBefore;
    std::optional<std::unordered_set<int>> idsAfter;
    std::unordered_set<int> reordered;
    std::size_t i = 0;
    std::size_t j = 0;
    const auto remove = [&] {
        change.removed.push_back({static_cast<std::uint32_t>(i), before[i]});
        ++i;
    };
    const auto add = [&] {
        change.added.push_back({static_cast<std::uint32_t>(j), after[j]});
        ++j;
    };
    while (i < before.size() || j < after.size()) {
        if (i == before.size()) {
            add();
        } else if (j == after.size()) {
            remove();
        } else if (before[i].id == after[j].id) {
            if (!sameContent(before[i], after[j])) {
                remove();
                add();
                continue;
            }
            const Place from = placeOf(before[i]);
            const Place to = placeOf(after[j]);
            if (!(from == to)) {
                change.moved.push_back({static_cast<std::uint32_t>(i), static_cast<std::uint32_t>(j), from, to});
            }
            ++i;
            ++j;
        } else {
            if (!idsBefore) {
                idsBefore = idsOf(before);
                idsAfter = idsOf(after);
            }
            if (idsBefore->count(after[j].id) == 0 || reordered.count(after[j].id) != 0) {
                add();
            } else {
                // Gone, or at another place in the list: taken out and put in.
                if (idsAfter->count(before[i].id) != 0) {
                    reordered.insert(before[i].id);
                }
                remove();
            }
        }
    }
    return change;
}

void TimelineChange::addContent(std::size_t index, const TimelineClip& before, const TimelineClip& after) {
    if (!sameContent(before, after)) {
        removed.push_back({static_cast<std::uint32_t>(index), before});
        added.push_back({static_cast<std::uint32_t>(index), after});
    }
}

void TimelineChange::applyTo(std::vector<TimelineClip>& clips, bool forward) const {
    for (const Moved& each : moved) {
        setPlace(clips[forward ? each.indexBefore : each.indexAfter], forward ? each.after : each.before);
    }
    const std::vector<Slot>& out = forward ? removed : added;
    const std::vector<Slot>& in = forward ? added : removed;
    const bool inPlace = std::equal(out.begin(), out.end(), in.begin(), in.end(),
                                    [](const Slot& a, const Slot& b) { return a.index == b.index; });
    if (inPlace) {
        for (const Slot& slot : in) {
            clips[slot.index] = slot.clip;
        }
        return;
    }
    // One pass that merges what stays with what comes in.
    std::vector<TimelineClip> result;
    result.reserve(clips.size() - out.size() + in.size());
    auto gone = out.begin();
    auto coming = in.begin();
    for (std::size_t index = 0; index < clips.size(); ++index) {
        if (gone != out.end() && gone->index == index) {
            ++gone;
            continue;
        }
        for (; coming != in.end() && coming->index == result.size(); ++coming) {
            result.push_back(coming->clip);
        }
        result.push_back(std::move(clips[index]));
    }
    for (; coming != in.end(); ++coming) {
        result.push_back(coming->clip);
    }
    clips = std::move(result);
}

void TimelineModel::apply(const TimelineChange& change, bool forward) {
    const Edit edit(*this);
    change.applyTo(clips_, forward);
    if (change.tracks) {
        tracks_ = change.tracks->to(forward);
    }
    if (change.markers) {
        markers_ = change.markers->to(forward);
    }
    if (change.captions) {
        captions_ = change.captions->to(forward);
    }
    if (change.marks) {
        inPointFrame_ = change.marks->to(forward).in;
        outPointFrame_ = change.marks->to(forward).out;
    }
    settleSelection();
    setPlayheadFrame(playheadFrame_);
}

std::size_t TimelineChange::bytes() const noexcept {
    std::size_t bytes = sizeof(TimelineChange) + moved.size() * sizeof(Moved);
    for (const std::vector<Slot>* list : {&removed, &added}) {
        for (const Slot& slot : *list) {
            bytes += sizeof(Slot) + slot.clip.sourcePath.size() + markerBytes(slot.clip.markers);
        }
    }
    if (tracks) {
        bytes += (tracks->before.size() + tracks->after.size()) * sizeof(TimelineTrack);
    }
    if (captions) { // one of the two is that of the next step
        bytes += captionBytes(*captions->after);
    }
    return bytes + (markers ? markerBytes(markers->before) + markerBytes(markers->after) : 0);
}
