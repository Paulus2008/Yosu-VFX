#pragma once

#include "BezierPath.h"
#include "backend/Tracking/Model/MotionMatrix.h"

#include <array>
#include <optional>

// How a tracker moves what is bound to it: its motion one frame before, at and
// one frame after a frame. Positions are 0..1 of a picture of `aspect`.
struct RotoMotion {
    std::array<std::optional<MotionMatrix>, 3> around;
    double aspect = 16.0 / 9.0;

    static RotoMotion at(const std::optional<MotionMatrix>& motion, double aspect) { return {{motion, motion, motion}, aspect}; }
    bool moves() const { return around[1].has_value(); }

    // `t` in -1 .. 1 frames: on the curve through the three frames.
    BezierPath::Vertex moved(const BezierPath::Vertex& p, float t = 0.0F) const;
    // The position that moved() takes to `p` at the frame itself.
    BezierPath::Vertex back(const BezierPath::Vertex& p) const;
    // How much larger things around `p` get.
    float scaleAt(const BezierPath::Vertex& p) const;

    // A point with its handles.
    BezierPoint moved(const BezierPoint& p, float t = 0.0F) const;
    BezierPoint back(const BezierPoint& p) const;
};
