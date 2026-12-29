#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

// The horizontal frame axis shared by the key time line and the curve
// editor below the node graph: the clip fills the width between the margins,
// each frame is one equal cell and a key sits in the middle of its cell.
struct FrameAxis {
    static constexpr double Margin = 8.0; // left / right, px

    std::int64_t first = 0;
    std::int64_t count = 0; // 0 = no clip
    double width = 0.0;     // of the widget

    double span() const noexcept { return std::max(1.0, width - 2.0 * Margin); }
    double cell() const noexcept { return count > 0 ? span() / static_cast<double>(count) : 0.0; }
    // Between frames too (curves).
    double x(double frame) const noexcept {
        return Margin + (frame - static_cast<double>(first) + 0.5) * cell();
    }
    std::int64_t frameAt(double x) const {
        if (count <= 0) {
            return first;
        }
        const auto index = static_cast<std::int64_t>(std::floor((x - Margin) / cell()));
        return first + std::clamp<std::int64_t>(index, 0, count - 1);
    }
};
