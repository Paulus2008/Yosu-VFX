#pragma once

#include "KernelFrame.h"

#include "backend/Effects/Stack/MathCurve.h"

// Pixel Math: one MathCurve program per channel over two pictures. CPU
// reference of Shaders/Effects/pixel_math.glsl.
namespace EffectKernels {

// Run-time variables of a pixel program (MathSymbol::slot).
namespace PixelSlot {
inline constexpr int X = 0; // 0..1 across the format
inline constexpr int Y = 1; // 0..1 down
inline constexpr int A = 2; // the channel's value of A
inline constexpr int B = 3; // the channel's value of B
inline constexpr int ChannelsA = 4; // ar ag ab aa
inline constexpr int ChannelsB = 8; // br bg bb ba
inline constexpr int Count = 12;
} // namespace PixelSlot

// a, b, ar..aa, br..ba, y as variables, k1..k3 and the frame's names as
// constants (x is the parser's own name).
MathSymbols pixelSymbols(const std::array<float, 3>& k, const MathFrame& frame);

// Parameters: channel mask (bit 0..3 = R G B A), the program, the format. The other
// channels keep A. `a` = held picture, `b` = current picture, straight
// alpha, unclamped.
Pixel pixelMath(const std::vector<float>& p, const Pixel& a, const Pixel& b, int width, int height,
                int x, int y);

} // namespace EffectKernels
