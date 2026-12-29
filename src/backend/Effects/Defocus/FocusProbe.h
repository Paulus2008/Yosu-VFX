#pragma once

#include "DefocusProgram.h"
#include "backend/Effects/Stack/EffectStack.h"

#include <QImage>
#include <QPointF>

#include <optional>

// The focus picker of a ZDefocus node: which picture holds its depth, and the
// distance a place of that picture means to the node.
struct FocusProbe {
    EffectStack graph; // Media Out shows the depth layer as r g b a
    int channel = 0;
    DefocusProgram::Depth depth = DefocusProgram::Depth::Distance;
    float nearest = 0.1F;
    float farthest = 100.0F;

    // Nothing if `nodeId` is no ZDefocus or has no picture wired in. `frame`:
    // where animated conventions are read.
    static std::optional<FocusProbe> of(const EffectStack& stack, int nodeId, std::int64_t frame);
    // `picture`: what `graph` puts out, float, never scaled. `at`: 0 .. 1.
    // Nothing where there is no depth (outside, infinitely far).
    std::optional<float> distanceAt(const QImage& picture, const QPointF& at) const;
};
