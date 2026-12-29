#pragma once

#include "TimelineTrack.h"

#include <cstddef>
#include <cstdint>
#include <vector>

struct TimelineClip;

// The hot data of the timeline as a structure of arrays: what is asked for on
// every frame and mouse move (playhead, layers, snapping, painting), without
// the clip records (paths, effects, markers) that only edits, inspector and
// export read. The records are the truth; TimelineModel builds this from them
// again after an edit, when it is asked for the first time.
//
// The arrays are grouped by track, sorted by start within one. Clips of one
// track never overlap, so the ends are sorted too and every question about a
// track is a binary search in its range. A place in the arrays is a "slot".
class TimelineLanes final {
public:
    enum Flag : std::uint8_t {
        Muted = 1U << 0U,
        Solo = 1U << 1U,
        Locked = 1U << 2U,
        Disabled = 1U << 3U,   // of the clip
        Hidden = 1U << 4U,     // track: muted, or another video track is solo
        HasMarkers = 1U << 5U, // of the clip
    };
    // The range of one track; the lanes are in the order of the tracks.
    struct Lane {
        int trackId = -1;
        std::uint32_t firstClip = 0;
        std::uint32_t clipCount = 0;
        bool video = false;
        std::uint8_t flags = 0;

        int begin() const noexcept { return static_cast<int>(firstClip); }
        int end() const noexcept { return static_cast<int>(firstClip + clipCount); }
    };

    // Keeps its memory. Clips on unknown tracks are left out.
    void rebuild(const TimelineTracks& tracks, const std::vector<TimelineClip>& clips);

    const std::vector<Lane>& lanes() const noexcept { return lanes_; }
    int videoLaneCount() const noexcept { return videoLanes_; }
    // Lane of a track, null: unknown.
    const Lane* laneOf(int trackId) const noexcept;

    int slotCount() const noexcept { return static_cast<int>(start_.size()); }
    int start(int slot) const noexcept { return start_[static_cast<std::size_t>(slot)]; }
    int end(int slot) const noexcept { return end_[static_cast<std::size_t>(slot)]; }
    int link(int slot) const noexcept { return link_[static_cast<std::size_t>(slot)]; }
    // Of the clip and its track.
    std::uint8_t flags(int slot) const noexcept { return flags_[static_cast<std::size_t>(slot)]; }
    // Index of the record in TimelineModel::clips().
    int clipIndex(int slot) const noexcept { return clip_[static_cast<std::size_t>(slot)]; }
    // Record of a clip id, -1: unknown.
    int clipIndexOfId(int clipId) const noexcept {
        return clipId >= 0 && clipId < static_cast<int>(clipOfId_.size()) ? clipOfId_[static_cast<std::size_t>(clipId)] : -1;
    }

    // The first slot of the lane that ends after `frame`; lane.end() if none.
    int firstEndingAfter(const Lane& lane, int frame) const noexcept;
    // The first slot of the lane that starts at or after `frame`.
    int firstStartingAt(const Lane& lane, int frame) const noexcept;
    // The slot that covers `frame`, -1: none.
    int slotAt(const Lane& lane, int frame) const noexcept;
    // Nothing of the lane lies in [from, to).
    bool isFree(const Lane& lane, int from, int to) const noexcept;
    // The topmost shown video slot at `frame` from lane `firstLane` on: not
    // hidden, not disabled. -1: none.
    int topPictureAt(int frame, int firstLane = 0) const noexcept;
    // One past the last frame of any clip.
    int endFrame() const noexcept;
    std::size_t bytes() const noexcept;

private:
    std::vector<int> start_;
    std::vector<int> end_;
    std::vector<int> link_;
    std::vector<int> clip_;
    std::vector<std::uint8_t> flags_;
    std::vector<Lane> lanes_;
    struct Place {
        int trackId;
        int lane;
    };
    std::vector<Place> laneOfId_; // sorted by track
    std::vector<int> clipOfId_;   // by clip id (the model counts them up)
    int videoLanes_ = 0;
};
