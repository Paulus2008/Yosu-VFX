#pragma once

#include "KeyedValues.h"

#include <array>

// Where a sound sits in the room, seen from the listener at the origin.
struct SpatialPosition {
    static constexpr int Values = 4;
    static constexpr const char* Ids[Values] = {"x", "y", "z", "radius"};

    float x = 0.0F;      // -1 left .. +1 right
    float y = 1.0F;      // -1 behind .. +1 in front
    float z = 0.0F;      //  0 ear height .. +1 above
    float radius = 0.0F; //  0 point .. 1 all speakers

    std::array<float, Values> values() const noexcept { return {x, y, z, radius}; }
    static SpatialPosition fromValues(const std::array<float, Values>& values) noexcept;
    // Inside the ranges above.
    SpatialPosition clamped() const noexcept;
    // One half of a stereo source here, a point: `side` -1 is left, +1 right.
    // The radius sets the halves apart, across the line from the listener to
    // the position; at radius 0 both sit on it. They come together near the
    // listener, so a flight through the centre does not swap them with a jump.
    SpatialPosition stereoHalf(float side) const noexcept;

    // How loud a source is here, linear: half the distance is twice as loud
    // (1/r). 1 at distance 1, where a new track sits; nearer than NearestLevel
    // it gets no louder.
    static constexpr float NearestLevel = 0.3F;
    float distanceGain() const noexcept;

    bool operator==(const SpatialPosition& other) const noexcept {
        return x == other.x && y == other.y && z == other.z && radius == other.radius;
    }
    bool operator!=(const SpatialPosition& other) const noexcept { return !(*this == other); }
};

using SpatialTrack = KeyedValues<SpatialPosition>;
