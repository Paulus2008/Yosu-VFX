#pragma once

#include "backend/Time/RationalTime.h"
#include "backend/Tracking/Model/MotionMatrix.h"

#include <cstdint>

// Where a block of credits is at a frame. Every place comes from the number of the
// frame and the exact rate alone, so no error adds up and every frame can be asked
// for by itself. Lengths are px, y down from the middle of the picture; the block
// lies on a plane that leans back about the lower edge of the picture.
struct CreditRoll {
    double pictureHeight = 1080.0;
    double blockHeight = 0.0;
    double speed = 0.0;       // px/s; 0: all of the way in `frames`
    std::int64_t frames = 0;
    FrameRate rate;
    bool wholePixels = false; // every frame moves by the same whole number of px
    double unit = 1.0;        // px of the output per px of the timeline, where the steps are counted
    double lean = 0.0;        // degrees, 0 = flat

    // Plane -> picture, in motion space (MotionMatrix.h).
    MotionMatrix plane() const;
    // The upper edge of what the picture shows of the plane.
    double upperEdge() const;
    // From below the picture until the last line is above it.
    double way() const;
    double moved(std::int64_t frame) const;
    // The middle of the block on the plane.
    double middle(std::int64_t frame) const { return 0.5 * (pictureHeight + blockHeight) - moved(frame); }
};
