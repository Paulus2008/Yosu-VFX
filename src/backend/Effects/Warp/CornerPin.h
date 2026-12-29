#pragma once

#include "backend/Effects/Catalog/EffectCatalog.h"
#include "backend/Tracking/Model/Corners.h"

#include <vector>

// The Corner Pin node: from its values and the tracker on its Motion port to
// the kernel CornerPin.
namespace CornerPin {

// Where the To corners lie: those of the node, those of the tracker, or the
// first moved by the second (CornerPinValues::Follow).
std::optional<Corners> target(const std::vector<float>& values, const std::optional<MotionMatrix>& motion,
                              const std::optional<Corners>& tracked, double aspect);

// Appends the passes: the picture through one homography, or with motion blur
// through one per moment of the shutter, whose corners move on the curve through
// the frames around. Corners without area give a clear picture.
bool append(EffectChain* chain, const std::vector<float>& values, const EffectContext& context, float filter);

} // namespace CornerPin
