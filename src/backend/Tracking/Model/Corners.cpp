#include "Corners.h"

#include <cmath>

namespace CornerGeometry {

namespace {

// Unit square (corners in the order of Corners) -> `quad`, motion space
// (Heckbert). Nothing without area.
std::optional<MotionMatrix> fromSquare(const Corners& quad, double aspect) {
    double x[4];
    double y[4];
    for (int i = 0; i < 4; ++i) {
        x[i] = (static_cast<double>(quad[static_cast<std::size_t>(i) * 2]) - 0.5) * aspect;
        y[i] = static_cast<double>(quad[static_cast<std::size_t>(i) * 2 + 1]) - 0.5;
    }
    const double sx = x[0] - x[1] + x[2] - x[3];
    const double sy = y[0] - y[1] + y[2] - y[3];
    const double dx1 = x[1] - x[2];
    const double dx2 = x[3] - x[2];
    const double dy1 = y[1] - y[2];
    const double dy2 = y[3] - y[2];
    const double determinant = dx1 * dy2 - dx2 * dy1;
    if (!(std::abs(determinant) > 1e-10)) {
        return std::nullopt;
    }
    const double g = (sx * dy2 - dx2 * sy) / determinant;
    const double h = (dx1 * sy - sx * dy1) / determinant;
    MotionMatrix result;
    result.m = {x[1] - x[0] + g * x[1], x[3] - x[0] + h * x[3], x[0],
                y[1] - y[0] + g * y[1], y[3] - y[0] + h * y[3], y[0], g, h, 1.0};
    // Every corner in front of the camera, else the plane is folded.
    if (!(1.0 + g > 1e-6) || !(1.0 + h > 1e-6) || !(1.0 + g + h > 1e-6) || !result.isFinite()) {
        return std::nullopt;
    }
    return result;
}

} // namespace

std::optional<MotionMatrix> homography(const Corners& from, const Corners& to, double aspect) {
    const std::optional<MotionMatrix> source = fromSquare(from, aspect);
    const std::optional<MotionMatrix> target = fromSquare(to, aspect);
    const std::optional<MotionMatrix> back = source ? source->inverse() : std::nullopt;
    if (!back || !target) {
        return std::nullopt;
    }
    MotionMatrix result = *target * *back;
    // The sign says which side is in front: that of the picture's corners.
    const double x = (static_cast<double>(from[0]) - 0.5) * aspect;
    const double y = static_cast<double>(from[1]) - 0.5;
    const double front = result.m[6] * x + result.m[7] * y + result.m[8];
    if (!(std::abs(front) > 1e-12)) {
        return std::nullopt;
    }
    for (double& value : result.m) {
        value /= front;
    }
    return result.isFinite() ? std::optional(result) : std::nullopt;
}

std::optional<Corners> moved(const Corners& corners, const MotionMatrix& motion, double aspect) {
    Corners result{};
    for (std::size_t i = 0; i < 8; i += 2) {
        const auto at = motion.map((static_cast<double>(corners[i]) - 0.5) * aspect, static_cast<double>(corners[i + 1]) - 0.5);
        if (!at) {
            return std::nullopt;
        }
        result[i] = static_cast<float>(at->first / aspect + 0.5);
        result[i + 1] = static_cast<float>(at->second + 0.5);
    }
    return result;
}

} // namespace CornerGeometry
