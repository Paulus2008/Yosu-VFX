#include "TrackPairing.h"

#include "TimelineLanes.h"

#include <algorithm>

std::vector<int> TrackPairingResolver::resolve(TimelineTrackType partner, int position, int parts, int from,
                                               int to) const {
    const bool video = partner == TimelineTrackType::Video;
    const int first = video ? 0 : lanes_.videoLaneCount();
    const int count = video ? lanes_.videoLaneCount() : static_cast<int>(lanes_.lanes().size()) - first;
    std::vector<int> positions;
    positions.reserve(static_cast<std::size_t>(std::max(0, parts)));
    for (int next = std::max(0, position); static_cast<int>(positions.size()) < parts; ++next) {
        if (next < count) {
            const TimelineLanes::Lane& lane = lanes_.lanes()[static_cast<std::size_t>(first + next)];
            if ((lane.flags & TimelineLanes::Locked) != 0 || !lanes_.isFree(lane, from, to)) {
                continue;
            }
        }
        positions.push_back(next);
    }
    return positions;
}
