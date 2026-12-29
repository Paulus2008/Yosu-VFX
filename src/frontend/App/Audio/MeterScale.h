#pragma once

#include "backend/Audio/Mix/AudioMix.h"

#include <QColor>

#include <algorithm>

// What every level of the Audio page has in common, so that the same signal looks
// the same in the mixer and in the room: range, fall and colours.
namespace MeterScale {

constexpr float FloorDb = -60.0F;
constexpr float LoudDb = -12.0F; // from here on the colour turns
constexpr float HotDb = -3.0F;
constexpr float FallDb = 0.7F; // per picture (~30 Hz: about 20 dB per second)

inline const QColor Good(0x3f, 0xb9, 0x6b);
inline const QColor Loud(0xe6, 0xc4, 0x47);
inline const QColor Over(0xe6, 0x5a, 0x4f);

// The next level to show after `shownDb`: up at once, down slowly.
inline float next(float shownDb, float peak) {
    return std::max({AudioMix::gainToDecibels(peak), shownDb - FallDb, FloorDb});
}

} // namespace MeterScale
