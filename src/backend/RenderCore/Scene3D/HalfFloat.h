#pragma once

#include <array>
#include <cstdint>

// IEEE half -> float (the readback of RGBA16F targets).
float halfToFloat(std::uint16_t half);
// The nearest half; beyond the largest one infinity.
std::uint16_t floatToHalf(float value);

// Linear -> 8-bit sRGB display value; NaN and negatives are 0. An overview, not
// colour-managed output.
std::uint8_t displayByteOf(float linear);
// The same for every half bit pattern: no pow per pixel.
const std::array<std::uint8_t, 65536>& halfToDisplayByte();
