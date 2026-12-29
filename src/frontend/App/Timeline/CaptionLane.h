#pragma once

#include "backend/Captions/CaptionTrack.h"

#include <QRect>
#include <QSize>

#include <functional>

class QPainter;

// The row of the captions between the ruler and the tracks of the timeline: what is
// where, and how it is drawn. The timeline has it as long as there are captions.
namespace CaptionLane {

inline constexpr int Height = 24;

enum class Part { None, Start, Body, End };
struct Hit {
    int index = -1;
    Part part = Part::None;
};

using FrameToX = std::function<int(std::int64_t)>;

Hit hit(const CaptionTrack& track, int x, std::int64_t frame, const FrameToX& toX);
// `area`: of the lane, with its header of `header` px. Only what lies in `exposed`,
// the frames [first, last] there, is drawn.
void paint(QPainter& painter, const CaptionTrack& track, const QRect& area, int header, const QRect& exposed, std::int64_t first,
           std::int64_t last, int selected, const FrameToX& toX);
// `track` with one caption dragged by `distance` frames; its neighbours stay, it
// stops at them.
CaptionTrack dragged(const CaptionTrack& track, const Hit& hit, std::int64_t distance);

} // namespace CaptionLane
