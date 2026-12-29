#pragma once

#include "App/Timeline/TimelineModel.h"

#include <initializer_list>
#include <limits>
#include <optional>
#include <vector>

// Snapping on the timeline: the frames something can snap to are collected
// once when a drag begins, sorted, and looked up on every mouse move.
class TimelineSnapEngine final {
public:
    // On screen, whatever the zoom: 9 frames at 1 px per frame, none but the
    // frame itself from 10 px per frame on.
    static constexpr int TolerancePixels = 9;

    // What moves with the drag and so is no target.
    struct Moving {
        std::vector<int> starts; // clips whose start moves
        std::vector<int> ends;
        // Timeline markers from this frame on.
        int markersFrom = std::numeric_limits<int>::max();
        bool playhead = false;
    };
    // The part of the timeline on screen.
    struct View {
        double pixelsPerFrame = 1.0;
        int firstFrame = 0;
        int lastFrame = std::numeric_limits<int>::max();
    };
    struct Snap {
        int offset = 0; // to be added to the dragged frames
        int frame = -1; // the target, -1: none in reach
    };

    void setEnabled(bool enabled) noexcept { enabled_ = enabled; }
    bool isEnabled() const noexcept { return enabled_; }

    // Clip edges, playhead, In and Out, markers of timeline and clips; `only`:
    // of the tracks of this type (those shown).
    void collect(const TimelineModel& model, std::optional<TimelineTrackType> only, const Moving& moving);
    // The shortest way that puts one of `edges` on a target.
    Snap snap(std::initializer_list<int> edges, const View& view) const noexcept;

    const std::vector<int>& targets() const noexcept { return targets_; } // sorted, unique

private:
    std::vector<int> targets_;
    bool enabled_ = true;
};
