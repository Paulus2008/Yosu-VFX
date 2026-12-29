#pragma once

#include "KernelFrame.h"

#include <QSize>

#include <array>
#include <vector>

class EffectChain;

// Motion blur along a layer of motion vectors (Shaders/Effects/vector_blur.glsl;
// the CPU reference is VectorBlur.cpp).
//
// A moving pixel is smeared along its way. A compute pass can only gather, so each
// pixel looks for those that pass over it: along the longest motion around it, and
// along its own. What a sample hits at its moment of the shutter counts; else
// the pixel shows itself, or what it uncovers if it has moved away. The longest
// motions come from tiles, so the cost hangs on the samples, not on the length.
//
//   VelocityTiles   motion (3), below; current = vectors -> per tile the longest
//                   way x y and its length in px, y down
//   VelocitySpread  reach in tiles; the longest way that gets to a tile
//   VectorBlur      motion (3), then samples, softness, shutter middle (share of
//                   its length), reach px; current = vectors, held = tiles, below
//                   them the picture
// Motion: channel of x and of y, share of a frame the shutter is open (times the
// scale of the vectors), longest way px.
namespace VectorBlur {

inline constexpr int Tile = 16;           // px
inline constexpr float MaximumLength = 500.0F; // px, of the whole way

struct Settings {
    int channelX = 0;
    int channelY = 1;
    float shutter = 0.5F; // share of a frame, times the scale of the vectors
    float middle = 0.0F;  // of the shutter from the frame, in shutter lengths
    int samples = 16;
    float softness = 0.25F;
    float longest = 200.0F;
};

inline QSize tilesOf(const QSize& picture) { return {(picture.width() + Tile - 1) / Tile, (picture.height() + Tile - 1) / Tile}; }

// The picture (held, popped) blurred along the vectors (current).
bool append(EffectChain* chain, const Settings& settings);

} // namespace VectorBlur

namespace EffectKernels {

Pixel velocityTiles(const std::vector<float>& p, const Frame& vectors, int x, int y);
Pixel velocitySpread(const std::vector<float>& p, const Frame& tiles, int x, int y);
Pixel vectorBlur(const std::vector<float>& p, const Frame& vectors, const Frame& tiles, const Frame& picture, int x, int y);

} // namespace EffectKernels
