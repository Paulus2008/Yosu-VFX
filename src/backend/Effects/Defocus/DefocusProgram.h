#pragma once

#include <QSize>

#include <array>
#include <vector>

// Depth of field from a depth layer (GPU: Shaders/Effects/defocus.glsl, CPU:
// Kernels/DefocusKernels). Four passes:
//
//   DefocusCoc     depth -> signed blur radius in px: > 0 in front of the
//                  focus, < 0 behind it. It also says who covers whom.
//   DefocusPack    radius -> an atlas of radii (Atlas below)
//   DefocusLevels  atlas + picture -> the same atlas of colours
//   DefocusGather  every pixel collects the discs that reach it
//
// Large discs are gathered from coarse levels: pixels are sorted into classes
// by their radius, class k is read at level k (texels of 2^k px), where its
// discs are 4 .. 16 texels wide. So a pixel costs the same at any radius. A
// pixel in front of the focus and one behind it never share a coarse texel, so
// neither bleeds into the other.
namespace DefocusProgram {

inline constexpr int Levels = 5;         // above the picture itself
inline constexpr float ClassRadius = 8.0F; // px of class 0; doubles per class
inline constexpr int TileSize = 32;      // px: which classes there are
inline constexpr float MaximumRadius = 512.0F;

enum class Depth : int { Distance = 0, Inverse = 1, Normalized = 2 };

enum CocIndex : int {
    Convention = 0,
    Channel = 1, // of the depth picture
    Near = 2,    // Normalized: distances of 0 and 1
    Far = 3,
    Focus = 4,
    HalfZone = 5, // sharp on each side of the focus
    Infinity = 6, // radius of what is infinitely far, px
    Limit = 7,    // largest radius, px
    CocFloats = 8
};
enum LevelsIndex : int { Gain = 0, Threshold = 1, LevelsFloats = 2 };
enum GatherIndex : int {
    // 0, 1: gain and threshold
    MaximumPx = 2,
    Blades = 3, // 0 = a circle
    Curvature = 4,
    TurnCos = 5,
    TurnSin = 6,
    Squeeze = 7, // height of a disc over its width
    CatsEye = 8,
    Share = 9, // area of the aperture over that of its circle
    Format = 10, // x y width height, shares
    GatherFloats = 14
};

struct Settings {
    Depth depth = Depth::Distance;
    int channel = 2;
    float nearest = 0.1F;
    float farthest = 100.0F;
    float focus = 5.0F;
    float zone = 0.0F;
    float infinity = 20.0F;
    float maximum = 100.0F;
    int blades = 0;
    float curvature = 0.0F;
    float rotation = 0.0F; // degrees
    float squeeze = 1.0F;
    float catsEye = 0.0F;
    float gain = 0.0F;
    float threshold = 1.0F;
};

std::vector<float> coc(const Settings& settings);
std::vector<float> levels(const Settings& settings);
std::vector<float> gather(const Settings& settings);

// Distance a depth value means; infinity for none (<= 0, not a number).
float distanceOf(float value, Depth depth, float nearest, float farthest);

// Where the levels lie in one picture: two columns, pixels in front of the
// focus and behind it. Beside the levels from 2 on: everything that is not in
// front (what a blurred edge uncovers), and the classes near each tile.
struct Atlas {
    int width = 0;  // of the picture
    int height = 0;
    int column = 0;
    std::array<int, Levels + 1> top{}; // first row of level 1 ..

    explicit Atlas(const QSize& picture);
    QSize size() const;
    static int divided(int length, int by) { return (length + by - 1) / by; }
};

} // namespace DefocusProgram
