#pragma once

#include "backend/Effects/Stack/EffectChain.h"
#include "backend/Tracking/Model/MotionMatrix.h"
#include "backend/Tracking/Model/TrackerParameters.h"

#include <algorithm>

// How the Transform and Merge nodes turn a tracked motion into a Transform
// pass (shared by both builders).
namespace EffectLibrary::TransformMotion {

// The tracked motion as a node applies it: `amount` of it (0 = none,
// interpolated in parameter space), inverted for Stabilize (mode 1).
inline MotionMatrix applied(const MotionMatrix& tracked, int mode, float amount) {
    const MotionMatrix partial = amount >= 1.0F
                                     ? tracked
                                     : MotionParameters::fromMatrix(tracked)
                                           .scaled(std::clamp(amount, 0.0F, 1.0F))
                                           .matrix();
    if (mode == 1) {
        const std::optional<MotionMatrix> inverse = partial.inverse();
        return inverse ? *inverse : MotionMatrix::identity();
    }
    return partial;
}

// Appends the Transform pass for `motion` with an edge choice (TransformEdge;
// Crop = transparent plus `cropZoom` around the centre) and a filter.
inline bool append(EffectChain* chain, MotionMatrix motion, int edge, int filter, float cropZoom) {
    if (edge == static_cast<int>(TransformEdge::Crop)) {
        const double zoom = std::clamp(static_cast<double>(cropZoom), 1.0, 4.0);
        motion = MotionMatrix::scaling(zoom, zoom) * motion;
        edge = static_cast<int>(TransformEdge::Transparent);
    }
    return chain->appendTransform(motion, std::clamp(edge, 0, 2), filter);
}

} // namespace EffectLibrary::TransformMotion
