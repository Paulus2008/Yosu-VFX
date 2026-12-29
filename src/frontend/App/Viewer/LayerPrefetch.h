#pragma once

#include <QString>

#include <functional>
#include <vector>

class TimelineModel;
struct TimelineClip;

// Looks ahead of the playhead for clips that come in below another one or as
// the partner of a transition, so that their decoder is open and has its first
// picture when they are seen. (The clip on top is TimelineWidget::upcomingVideo.)
//
// Every frame of the timeline is looked at once: while playing that is the one
// that came into reach, only after a jump all of them.
class LayerPrefetch final {
public:
    struct Arrival {
        const TimelineClip* clip = nullptr;
        int frame = 0;        // of the timeline, its first
        bool partner = false; // of a transition; else it lies below
    };
    // Those within `reach` frames that were not told before.
    std::vector<Arrival> advance(const TimelineModel& timeline, int playhead, int reach);
    // The timeline was edited: look again.
    void reset() noexcept { seen_ = -1; }

private:
    int seen_ = -1; // the last frame looked at
};
