#include "TimelineSnapEngine.h"

#include <algorithm>
#include <cstdlib>

namespace {

bool contains(const std::vector<int>& sorted, int id) noexcept {
    return std::binary_search(sorted.begin(), sorted.end(), id);
}

} // namespace

void TimelineSnapEngine::collect(const TimelineModel& model, std::optional<TimelineTrackType> only,
                                 const Moving& moving) {
    std::vector<int> starts = moving.starts;
    std::vector<int> ends = moving.ends;
    std::sort(starts.begin(), starts.end());
    std::sort(ends.begin(), ends.end());
    targets_.clear(); // keeps its memory for the next drag
    targets_.push_back(0);
    const TimelineLanes& lanes = model.lanes();
    for (const TimelineLanes::Lane& lane : lanes.lanes()) {
        if (only && lane.video != (*only == TimelineTrackType::Video)) {
            continue;
        }
        for (int slot = lane.begin(); slot < lane.end(); ++slot) {
            const TimelineClip& clip = model.clips()[static_cast<std::size_t>(lanes.clipIndex(slot))];
            const bool startMoves = !starts.empty() && contains(starts, clip.id);
            const bool endMoves = !ends.empty() && contains(ends, clip.id);
            if (!startMoves) {
                targets_.push_back(lanes.start(slot));
            }
            if (!endMoves) {
                targets_.push_back(lanes.end(slot));
            }
            if ((lanes.flags(slot) & TimelineLanes::HasMarkers) != 0 && !(startMoves && endMoves)) {
                for (const auto& [frame, length] : TimelineModel::visibleMarkerRanges(clip)) {
                    targets_.push_back(frame);
                }
            }
        }
    }
    for (const ClipMarker& marker : model.markers()) {
        if (marker.sourceFrame < moving.markersFrom) {
            targets_.push_back(static_cast<int>(marker.sourceFrame));
        }
    }
    targets_.push_back(model.inPointFrame());
    targets_.push_back(model.outPointFrame());
    if (!moving.playhead) {
        targets_.push_back(model.playheadFrame());
    }
    std::sort(targets_.begin(), targets_.end());
    targets_.erase(std::unique(targets_.begin(), targets_.end()), targets_.end());
}

TimelineSnapEngine::Snap TimelineSnapEngine::snap(std::initializer_list<int> edges, const View& view) const noexcept {
    Snap best;
    if (!enabled_) {
        return best;
    }
    int reach = static_cast<int>(TolerancePixels / view.pixelsPerFrame);
    for (const int edge : edges) {
        const auto after = std::lower_bound(targets_.begin(), targets_.end(), edge);
        for (const auto target : {after, after == targets_.begin() ? targets_.end() : after - 1}) {
            if (target == targets_.end() || *target < view.firstFrame || *target > view.lastFrame) {
                continue;
            }
            const int distance = std::abs(*target - edge);
            if (distance < reach || (distance == reach && best.frame < 0)) {
                reach = distance;
                best = {*target - edge, *target};
            }
        }
    }
    return best;
}
