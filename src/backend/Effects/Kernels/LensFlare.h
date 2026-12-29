#pragma once

#include "KernelFrame.h"

#include <QSize>

#include <array>
#include <vector>

class EffectChain;

// What a lens makes of bright lights (Shaders/Effects/lensflare.glsl; the CPU
// reference is LensFlare.cpp). The lights are found in the picture, or given.
//
//   FlareTiles    threshold, softness; the light above it, summed over Columns x
//                 Rows tiles. Left half of the target: sum of x w, y w (shares of
//                 the picture), w; right half: the colours. Shares of the picture
//                 area, so the size of the picture does not matter
//   FlareGather   none; a tile brighter than its neighbours takes what they have,
//                 the others are 0. A light on the border of tiles stays whole
//   FlareLights   how many (<= MostLights); 2 texels a light, the strongest first:
//                 x, y, weight; colour. Each less by what the first one left out
//                 has, so lights come and go without a jump
//   FlareDraw     FlareProgram; current = FlareLights, held = dirt, below it the
//                 picture
// The first three have the size they read behind that.
namespace FlareProgram {

inline constexpr int Columns = 32;
inline constexpr int Rows = 18;
inline constexpr int MostLights = 8;
inline const QSize TilesSize{2 * Columns, Rows};
inline const QSize LightsSize{2 * MostLights, 1};

// Lengths are picture heights, angles radians.
enum Value : std::size_t {
    Detected,                   // lights of FlareLights that count
    FormatX, FormatY, FormatWidth, FormatHeight,
    FlareOnly,
    Blades, Turn, Roundness,    // of the iris; 1 = a circle
    Squeeze,                    // ghosts so much higher than wide (anamorphic)
    Glow, GlowSize,
    Streak, StreakLength, StreakThickness, StreakRed, StreakGreen, StreakBlue, StreakTurn,
    Star, StarSize,
    Halo, HaloSize,
    Dispersion,                 // how far red and blue part
    Dirt, DirtScale, DirtPicture, // DirtPicture: the held one, else dust of its own
    GivenCount, GhostCount,
    Header
};
// Then the given lights: x, y (shares of the format), r, g, b ...
inline constexpr std::size_t LightFloats = 5;
// ... and the ghosts: place along the axis through the middle (1 = opposite the
// light), size, how bright the rim is, dispersion (times the common one), r, g, b.
inline constexpr std::size_t GhostFloats = 7;
inline constexpr int MostGiven = 16;
inline constexpr int MostGhosts = 32;

bool isValid(const std::vector<float>& parameters);

} // namespace FlareProgram

struct FlareLight {
    std::array<float, 2> at{0.5F, 0.5F}; // shares of the picture, y down
    std::array<float, 3> colour{1.0F, 1.0F, 1.0F};
};

struct FlareSettings {
    enum class Lens : int { Prime = 0, Zoom = 1, Anamorphic = 2, Vintage = 3 };
    Lens lens = Lens::Anamorphic;
    int detected = 4; // 0 = only the given ones
    float threshold = 1.0F;
    float softness = 0.5F;
    std::vector<FlareLight> given;
    float intensity = 1.0F;
    float ghosts = 1.0F;
    float ghostSize = 1.0F;
    float dispersion = 1.0F;
    int blades = 8;
    float bladeTurn = 0.0F; // degrees
    float roundness = 0.2F;
    float glow = 1.0F;
    float streak = 1.0F;
    float streakLength = 1.0F;
    float streakThickness = 0.004F;
    float streakTurn = 0.0F; // degrees
    std::array<float, 3> streakTint{0.25F, 0.5F, 1.0F};
    float star = 0.5F;
    float starSize = 0.35F;
    float halo = 0.3F;
    float haloSize = 0.4F;
    float dirt = 0.0F;
    float dirtScale = 1.0F;
    bool dirtPicture = false;
    bool flareOnly = false;
};

namespace LensFlare {
// The current picture is the dirt (or, without one, the picture again), the held
// one is the picture.
bool append(EffectChain* chain, const FlareSettings& settings);
} // namespace LensFlare

namespace EffectKernels {

Pixel flareTiles(const std::vector<float>& p, const Frame& picture, int x, int y);
Pixel flareGather(const Frame& tiles, int x, int y);
Pixel flareLights(const std::vector<float>& p, const Frame& gathered, int x, int y);
Pixel flareDraw(const std::vector<float>& p, const Frame& lights, const Frame& dirt, const Frame& picture, int x, int y);

} // namespace EffectKernels
