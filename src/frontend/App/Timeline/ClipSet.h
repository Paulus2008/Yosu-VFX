#pragma once

#include "TimelineModel.h"

#include <cstdint>
#include <vector>

// Copied clips, independent of the timeline they came from: start frames count
// from the first one, `trackId` is an index into `tracks`. Effects, grades and
// looks are shared with the originals, so a copy costs little more than the
// clip records.
struct ClipSet {
    struct Track {
        TimelineTrackType type = TimelineTrackType::Video;
        int position = 0; // among those of its type
    };
    // The project they are of: multicam groups are known only there.
    std::uint64_t project = 0;
    FrameRate rate{24, 1};
    std::vector<Track> tracks;
    std::vector<TimelineClip> clips;

    bool empty() const noexcept { return clips.empty(); }
    int frames() const noexcept;
    // Counted in frames of `target`, with every key.
    ClipSet at(const FrameRate& target) const;
};

// What of a clip is given to others.
struct ClipAttributes {
    bool look = true; // place, cropping, blending; for sound the volume
    bool effects = true;
    bool grade = true;
    bool fades = true;
};

// Of sorted ids. Transitions are kept only if the clip before comes along.
ClipSet copyClips(const TimelineModel& timeline, const std::vector<int>& ids);
