#pragma once

#include "TimelineTrack.h"

#include <vector>

class TimelineLanes;

// Which tracks the parts of one source go to: the k-th video track belongs to
// the k-th audio track. Only a question; TimelineModel::ensureTracks() makes
// the tracks the answer needs, in the same edit that places the clips.
class TrackPairingResolver final {
public:
    explicit TrackPairingResolver(const TimelineLanes& lanes) : lanes_(lanes) {}

    // Positions (from 0, within the type `partner`) for `parts` clips that
    // cover [from, to): the first at `position` or the next higher one
    // that is free there and not locked, every further part on the next such
    // track after the one before. A position beyond the last track: one that has to
    // be made. The answer depends on nothing but the arguments and the lanes,
    // and names no track with a clip in the range.
    std::vector<int> resolve(TimelineTrackType partner, int position, int parts, int from, int to) const;

private:
    const TimelineLanes& lanes_;
};
