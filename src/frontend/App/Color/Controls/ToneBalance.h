#pragma once

#include <array>
#include <cmath>
#include <cstddef>

// Splits a per-channel grade value (lift, gamma, gain, offset) into what a
// colour wheel column shows: a master (the mean of r, g, b) and a colour
// balance (x, y) in the unit disk, the deviation of the channels from the
// master. join() is the exact inverse, so wheel and master edit the same
// three values without drift.
//
// Channel c deviates by range * (x cos h_c + y sin h_c), with the hue angles
// h = 90° (red, top), 210° (green), 330° (blue); (x, y) = (0, 0) is neutral.
// `range` is the deviation at the rim of the wheel.
namespace ToneBalance {

struct Split {
    float master = 0.0F;
    float x = 0.0F;
    float y = 0.0F;
};

// `range` of the wheels: lift and offset, gamma and gain.
inline constexpr float NarrowRange = 0.25F;
inline constexpr float WideRange = 0.5F;

inline constexpr double Pi = 3.14159265358979323846;
inline constexpr std::array<float, 3> HueDegrees{90.0F, 210.0F, 330.0F};

inline float hueRadians(int channel) {
    return HueDegrees[static_cast<std::size_t>(channel)] * static_cast<float>(Pi) / 180.0F;
}

inline Split split(const std::array<float, 3>& rgb, float range) {
    Split result;
    result.master = (rgb[0] + rgb[1] + rgb[2]) / 3.0F;
    if (range <= 0.0F) {
        return result;
    }
    for (int channel = 0; channel < 3; ++channel) {
        const float deviation = rgb[static_cast<std::size_t>(channel)] - result.master;
        result.x += deviation * std::cos(hueRadians(channel));
        result.y += deviation * std::sin(hueRadians(channel));
    }
    // sum cos^2 = sum sin^2 = 3/2 over the three hues.
    result.x *= 2.0F / (3.0F * range);
    result.y *= 2.0F / (3.0F * range);
    return result;
}

inline std::array<float, 3> join(const Split& value, float range) {
    std::array<float, 3> rgb{};
    for (int channel = 0; channel < 3; ++channel) {
        rgb[static_cast<std::size_t>(channel)] =
            value.master + range * (value.x * std::cos(hueRadians(channel)) +
                                    value.y * std::sin(hueRadians(channel)));
    }
    return rgb;
}

} // namespace ToneBalance
