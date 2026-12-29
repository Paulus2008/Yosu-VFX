#include "TimelineLanes.h"

#include "TimelineModel.h"

#include <algorithm>

void TimelineLanes::rebuild(const TimelineTracks& tracks, const std::vector<TimelineClip>& clips) {
    const bool anySolo = std::any_of(tracks.begin(), tracks.end(), [](const TimelineTrack& track) {
        return track.type == TimelineTrackType::Video && track.solo;
    });
    lanes_.clear();
    laneOfId_.clear();
    videoLanes_ = 0;
    for (const TimelineTrack& track : tracks) {
        Lane lane;
        lane.trackId = track.id;
        lane.video = track.type == TimelineTrackType::Video;
        const bool hidden = lane.video && (track.muted || (anySolo && !track.solo));
        lane.flags = static_cast<std::uint8_t>((track.muted ? Muted : 0) | (track.solo ? Solo : 0) |
                                               (track.locked ? Locked : 0) | (hidden ? Hidden : 0));
        videoLanes_ += lane.video ? 1 : 0;
        laneOfId_.push_back({track.id, static_cast<int>(lanes_.size())});
        lanes_.push_back(lane);
    }
    std::sort(laneOfId_.begin(), laneOfId_.end(), [](const Place& a, const Place& b) { return a.trackId < b.trackId; });

    // Counted per lane, put into the ranges, then each range sorted: nearly
    // in order already, as clips are mostly added from left to right.
    clipOfId_.clear();
    for (std::size_t index = 0; index < clips.size(); ++index) {
        const TimelineClip& clip = clips[index];
        if (const Lane* lane = laneOf(clip.trackId)) {
            ++lanes_[static_cast<std::size_t>(lane - lanes_.data())].clipCount;
        }
        if (clip.id < 0) {
            continue;
        }
        if (clip.id >= static_cast<int>(clipOfId_.size())) {
            clipOfId_.resize(static_cast<std::size_t>(clip.id) + 1, -1);
        }
        clipOfId_[static_cast<std::size_t>(clip.id)] = static_cast<int>(index);
    }
    std::uint32_t total = 0;
    for (Lane& lane : lanes_) {
        lane.firstClip = total;
        total += lane.clipCount;
        lane.clipCount = 0;
    }
    clip_.resize(total);
    for (std::size_t index = 0; index < clips.size(); ++index) {
        if (const Lane* found = laneOf(clips[index].trackId)) {
            Lane& lane = lanes_[static_cast<std::size_t>(found - lanes_.data())];
            clip_[lane.firstClip + lane.clipCount++] = static_cast<int>(index);
        }
    }
    start_.resize(total);
    end_.resize(total);
    link_.resize(total);
    flags_.resize(total);
    const auto startsBefore = [&clips](int a, int b) {
        return clips[static_cast<std::size_t>(a)].startFrame < clips[static_cast<std::size_t>(b)].startFrame;
    };
    for (const Lane& lane : lanes_) {
        const auto first = clip_.begin() + lane.begin();
        const auto last = clip_.begin() + lane.end();
        if (!std::is_sorted(first, last, startsBefore)) {
            std::sort(first, last, startsBefore);
        }
        for (int slot = lane.begin(); slot < lane.end(); ++slot) {
            const auto at = static_cast<std::size_t>(slot);
            const TimelineClip& clip = clips[static_cast<std::size_t>(clip_[at])];
            start_[at] = clip.startFrame;
            end_[at] = clip.endFrame();
            link_[at] = clip.linkGroupId;
            flags_[at] = static_cast<std::uint8_t>(lane.flags | (clip.disabled ? Disabled : 0) |
                                                   (clip.markers.empty() ? 0 : HasMarkers));
        }
    }
}

const TimelineLanes::Lane* TimelineLanes::laneOf(int trackId) const noexcept {
    const auto found = std::lower_bound(laneOfId_.begin(), laneOfId_.end(), trackId,
                                        [](const Place& place, int id) { return place.trackId < id; });
    return found != laneOfId_.end() && found->trackId == trackId ? &lanes_[static_cast<std::size_t>(found->lane)]
                                                                 : nullptr;
}

int TimelineLanes::firstEndingAfter(const Lane& lane, int frame) const noexcept {
    return static_cast<int>(std::upper_bound(end_.begin() + lane.begin(), end_.begin() + lane.end(), frame) -
                            end_.begin());
}

int TimelineLanes::firstStartingAt(const Lane& lane, int frame) const noexcept {
    return static_cast<int>(std::lower_bound(start_.begin() + lane.begin(), start_.begin() + lane.end(), frame) -
                            start_.begin());
}

int TimelineLanes::slotAt(const Lane& lane, int frame) const noexcept {
    const int slot = firstEndingAfter(lane, frame);
    return slot < lane.end() && start(slot) <= frame ? slot : -1;
}

bool TimelineLanes::isFree(const Lane& lane, int from, int to) const noexcept {
    const int slot = firstEndingAfter(lane, from);
    return slot == lane.end() || start(slot) >= to;
}

int TimelineLanes::topPictureAt(int frame, int firstLane) const noexcept {
    for (int index = firstLane; index < videoLanes_; ++index) {
        const Lane& lane = lanes_[static_cast<std::size_t>(index)];
        if ((lane.flags & Hidden) != 0) {
            continue;
        }
        const int slot = slotAt(lane, frame);
        if (slot >= 0 && (flags(slot) & Disabled) == 0) {
            return slot;
        }
    }
    return -1;
}

int TimelineLanes::endFrame() const noexcept {
    int last = 0;
    for (const Lane& lane : lanes_) {
        if (lane.clipCount > 0) {
            last = std::max(last, end(lane.end() - 1));
        }
    }
    return last;
}

std::size_t TimelineLanes::bytes() const noexcept {
    return (start_.capacity() + end_.capacity() + link_.capacity() + clip_.capacity() + clipOfId_.capacity()) * sizeof(int) +
           flags_.capacity() + lanes_.capacity() * sizeof(Lane) + laneOfId_.capacity() * sizeof(Place);
}
