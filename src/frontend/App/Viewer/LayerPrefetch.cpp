#include "LayerPrefetch.h"

#include "App/Timeline/TimelineModel.h"

#include <algorithm>

std::vector<LayerPrefetch::Arrival> LayerPrefetch::advance(const TimelineModel& timeline, int playhead, int reach) {
    std::vector<Arrival> arrivals;
    const int last = std::min(playhead + reach, timeline.totalFrames() - 1);
    const int from = seen_ >= playhead && seen_ <= playhead + reach ? seen_ + 1 : playhead + 1;
    if (from > last) {
        return arrivals;
    }
    TimelineFrameLayers before = timeline.layersAt(from - 1);
    for (int frame = from; frame <= last; ++frame) {
        TimelineFrameLayers layers = timeline.layersAt(frame);
        if (layers.secondary && layers.secondary != before.secondary) {
            arrivals.push_back({layers.secondary, frame, true});
        }
        for (const TimelineFrameLayers::Below& below : layers.below) {
            const bool there = std::any_of(before.below.begin(), before.below.end(),
                                           [&below](const TimelineFrameLayers::Below& other) { return other.clip == below.clip; });
            if (!there) {
                arrivals.push_back({below.clip, frame, false});
            }
        }
        before = std::move(layers);
    }
    seen_ = last;
    return arrivals;
}
