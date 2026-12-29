#pragma once

#include "KeyedValues.h"

#include <algorithm>
#include <array>
#include <cmath>

// How the sound field of an ambisonic recording is turned around the
// listener, in degrees. All 0: as it was recorded. The roll comes first, then
// the pitch, then the yaw.
struct SoundfieldRotation {
    static constexpr int Values = 3;
    static constexpr const char* Ids[Values] = {"yaw", "pitch", "roll"};
    static constexpr float MaximumYaw = 360.0F; // a whole turn between two keys
    static constexpr float MaximumTilt = 180.0F;

    float yaw = 0.0F;   // to the right: what was in front is then on the right
    float pitch = 0.0F; // up: what was in front is then above
    float roll = 0.0F;  // to the right: what was above is then on the right

    std::array<float, Values> values() const noexcept { return {yaw, pitch, roll}; }
    static SoundfieldRotation fromValues(const std::array<float, Values>& values) noexcept {
        return {values[0], values[1], values[2]};
    }
    SoundfieldRotation clamped() const noexcept {
        return {std::clamp(yaw, -MaximumYaw, MaximumYaw), std::clamp(pitch, -MaximumTilt, MaximumTilt),
                std::clamp(roll, -MaximumTilt, MaximumTilt)};
    }

    bool operator==(const SoundfieldRotation& other) const noexcept {
        return yaw == other.yaw && pitch == other.pitch && roll == other.roll;
    }
    bool operator!=(const SoundfieldRotation& other) const noexcept { return !(*this == other); }
};

using RotationTrack = KeyedValues<SoundfieldRotation>;

// A rotation ready to turn directions (room axes: x right, y front, z up). The
// decoder and the picture of the room turn with the same one.
class FieldTurn final {
public:
    explicit FieldTurn(const SoundfieldRotation& rotation) noexcept
        : cosYaw_(std::cos(rotation.yaw * Radians)), sinYaw_(std::sin(rotation.yaw * Radians)),
          cosPitch_(std::cos(rotation.pitch * Radians)), sinPitch_(std::sin(rotation.pitch * Radians)),
          cosRoll_(std::cos(rotation.roll * Radians)), sinRoll_(std::sin(rotation.roll * Radians)) {}

    std::array<float, 3> operator()(const std::array<float, 3>& from) const noexcept {
        const float x1 = cosRoll_ * from[0] + sinRoll_ * from[2];
        const float z1 = cosRoll_ * from[2] - sinRoll_ * from[0];
        const float y2 = cosPitch_ * from[1] - sinPitch_ * z1;
        const float z2 = sinPitch_ * from[1] + cosPitch_ * z1;
        return {cosYaw_ * x1 + sinYaw_ * y2, cosYaw_ * y2 - sinYaw_ * x1, z2};
    }

private:
    static constexpr float Radians = 3.14159265358979F / 180.0F;
    float cosYaw_, sinYaw_, cosPitch_, sinPitch_, cosRoll_, sinRoll_;
};
