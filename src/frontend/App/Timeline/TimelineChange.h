#pragma once

#include "TimelineModel.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

// What one edit did to the timeline: only the clips it touched, before and
// after. An edit that moves everything behind the playhead changes numbers of
// many clips, so these are kept as numbers (`moved`); whole clips are kept only
// where one came, went or has other content (`removed`, `added`). The tracks
// are few numbers each: kept as a whole, if they changed.
struct TimelineChange {
    struct Place {
        int trackId = 0;
        int start = 0;
        int duration = 0;
        int sourceStart = 0;

        bool operator==(const Place& other) const noexcept {
            return trackId == other.trackId && start == other.start && duration == other.duration &&
                   sourceStart == other.sourceStart;
        }
    };
    struct Moved {
        std::uint32_t indexBefore = 0; // in TimelineModel::clips()
        std::uint32_t indexAfter = 0;
        Place before;
        Place after;
    };
    struct Slot {
        std::uint32_t index = 0; // removed: in the list before, added: after
        TimelineClip clip;
    };
    template<typename T>
    struct Swap {
        T before;
        T after;
        const T& to(bool forward) const noexcept { return forward ? after : before; }
    };

    std::vector<Moved> moved;
    std::vector<Slot> removed; // sorted by index, as `added`
    std::vector<Slot> added;   // a clip in both was changed
    std::optional<Swap<TimelineTracks>> tracks;
    std::optional<Swap<std::vector<ClipMarker>>> markers; // of the timeline
    std::optional<Swap<TimelineMarks>> marks;
    std::optional<Swap<std::shared_ptr<const CaptionTrack>>> captions;

    bool isEmpty() const noexcept {
        return moved.empty() && removed.empty() && added.empty() && !tracks && !markers && !marks && !captions;
    }
    // Clips got other content, all of them stayed, and nothing else happened.
    bool isContentOnly() const noexcept {
        return moved.empty() && !tracks && !markers && !marks && !captions && !removed.empty() &&
               std::equal(removed.begin(), removed.end(), added.begin(), added.end(),
                          [](const Slot& a, const Slot& b) { return a.index == b.index && a.clip.id == b.clip.id; });
    }
    // Memory it holds, without what clips share (effects, grade).
    std::size_t bytes() const noexcept;

    // The clips part. The order of the clips is kept exactly.
    static TimelineChange between(const std::vector<TimelineClip>& before, const std::vector<TimelineClip>& after);
    // Another content for the clip at `index`, whose place stays; from the
    // first index to the last.
    void addContent(std::size_t index, const TimelineClip& before, const TimelineClip& after);
    // Makes `clips`, the list before (forward) or after, the other one.
    void applyTo(std::vector<TimelineClip>& clips, bool forward) const;
};
