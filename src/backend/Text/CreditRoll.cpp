#include "CreditRoll.h"

#include <algorithm>
#include <cmath>

namespace {

constexpr double Distance = 1.2; // of the eye from the lower edge, picture heights
constexpr double Farthest = 8.0; // picture heights of a leaning plane that are used

struct Turn {
    double c;
    double s;
};
Turn turnOf(double degrees) {
    const double angle = std::clamp(degrees, 0.0, 85.0) * 3.14159265358979323846 / 180.0;
    return {std::cos(angle), std::sin(angle)};
}

} // namespace

MotionMatrix CreditRoll::plane() const {
    if (!(lean > 0.0)) {
        return MotionMatrix::identity();
    }
    // A point Y of the plane is (0.5 - Y) sin deeper than the lower edge and
    // (0.5 - Y) cos above it; the eye looks at the middle of the picture.
    const auto [c, s] = turnOf(lean);
    return {{Distance, 0.0, 0.0, 0.0, Distance * c, 0.5 * Distance * (1.0 - c), 0.0, -s, Distance + 0.5 * s}};
}

double CreditRoll::upperEdge() const {
    if (!(lean > 0.0)) {
        return -0.5 * pictureHeight;
    }
    const auto [c, s] = turnOf(lean);
    const double slope = Distance * c - 0.5 * s; // 0: the upper edge of the picture is the horizon
    const double edge = slope > 1e-6 ? -(0.5 * Distance * (2.0 - c) + 0.25 * s) / slope : -Farthest;
    return std::max(edge, -Farthest) * pictureHeight;
}

double CreditRoll::way() const { return 0.5 * pictureHeight - upperEdge() + blockHeight; }

double CreditRoll::moved(std::int64_t frame) const {
    const double scale = unit > 0.0 ? unit : 1.0;
    if (!(speed > 0.0)) {
        const std::int64_t steps = std::max<std::int64_t>(1, frames - 1);
        if (!wholePixels) {
            return way() * static_cast<double>(frame) / static_cast<double>(steps);
        }
        const double step = std::ceil(way() / scale / static_cast<double>(steps) - 1e-9);
        return std::round(step * static_cast<double>(frame) * scale);
    }
    if (!wholePixels) {
        // One division at the end: exact also at 24000/1001.
        return speed * static_cast<double>(frame * rate.den) / static_cast<double>(rate.num);
    }
    const double step = std::max(1.0, std::round(speed / scale * static_cast<double>(rate.den) / static_cast<double>(rate.num)));
    return std::round(step * static_cast<double>(frame) * scale);
}
