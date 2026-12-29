#pragma once

#include "MotionMatrix.h"

#include <array>
#include <optional>

// Four points of a plane in the picture: x y of top left, top right, bottom
// right, bottom left, as shares of the picture (y down).
using Corners = std::array<float, 8>;

namespace CornerGeometry {

inline constexpr Corners WholePicture{0.0F, 0.0F, 1.0F, 0.0F, 1.0F, 1.0F, 0.0F, 1.0F};

// The homography that takes `from` to `to`, in motion space of a picture of
// `aspect` (width / height). Nothing if either has no area or is folded so that
// a corner would lie behind the camera.
std::optional<MotionMatrix> homography(const Corners& from, const Corners& to, double aspect);
// `corners` moved by `motion`; nothing if one lies behind the camera.
std::optional<Corners> moved(const Corners& corners, const MotionMatrix& motion, double aspect);

} // namespace CornerGeometry
