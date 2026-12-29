#pragma once

#include "KernelFrame.h"

#include <QSize>
#include <QString>

#include <array>
#include <optional>
#include <vector>

class EffectChain;

// Dense motion between two pictures, both ways at once
// (Shaders/Effects/optical_flow.glsl; the CPU reference is OpticalFlow.cpp).
//
// The variational method of Brox et al.: the brightness, freed of its local mean
// and contrast, is followed from coarse to fine; on each level the pictures are
// warped by the motion so far, and Jacobi steps solve the linearised equations
// with robust weights (L1-like) on the data and on the smoothness, less smooth
// across edges of the picture.
//
// State: r g the motion from A to B at each pixel of A, b a from B to A at each
// pixel of B; pixels of its level, x right, y down.
//
//   FlowPair      none; current = B, held = A -> brightness of A, of B
//   FlowDown      none; half the size
//   FlowFeatures  none; brightness -> A and B freed of mean and contrast, how
//                 much smoothness holds at each pixel of A, of B
//   FlowUp        none; the state at the size of the held features
//   FlowMedian    none; 3 x 3, each number alone
//   FlowData      way (0 A to B, 1 back); current = state, held = features ->
//                 slope x y and offset c of slope . motion + c = 0 (in pixels
//                 across the edge; 0 0 0 where the motion leaves the picture),
//                 smoothness
//   FlowRelax     smoothness; current = state, held = data A to B, below it
//                 data back
//   FlowLayer     which (Layer), occlusion threshold px; current = state, held =
//                 the picture whose size counts
//   FlowBlend     time 0..1 between A and B, occlusion threshold px, artifact
//                 suppression 0..1, fallback (0 crossfade, 1 nearest); current =
//                 state, held = B, below it A
// Kernels that read a state or pair of another size have its size behind that.
namespace OpticalFlow {

struct Settings {
    int level = 1;            // the finest level: 0 the picture, 1 half, 2 a quarter
    float smoothness = 1.0F;  // times the usual weight
    int warps = 3;            // per level
    int steps = 12;           // Jacobi steps per warp
};

// What the Optical Flow node adds to the layers of its input.
//   velocity      r g pixels to the next frame, right and up (as Render 3D)
//   velocityback  the same to the frame before the next, seen from the next
//   occlusion     r 1 where a pixel is hidden in the next frame, g where one of
//                 the next frame was hidden in this
enum class Layer : int { Forward = 0, Backward = 1, Occlusion = 2 };
inline constexpr std::array<const char*, 3> LayerNames{"velocity", "velocityback", "occlusion"};
std::optional<Layer> layerNamed(const QString& name);

// The state between A (held, popped) and B (current); `size` of both.
bool append(EffectChain* chain, const QSize& size, const Settings& settings);

} // namespace OpticalFlow

namespace EffectKernels {

Pixel flowPair(const Frame& b, const Frame& a, int x, int y);
Pixel flowDown(const Frame& pair, int x, int y);
Pixel flowFeatures(const Frame& pair, int x, int y);
Pixel flowUp(const Frame& state, const Frame& features, int x, int y);
Pixel flowMedian(const Frame& state, int x, int y);
Pixel flowData(const std::vector<float>& p, const Frame& state, const Frame& features, int x, int y);
Pixel flowRelax(const std::vector<float>& p, const Frame& state, const Frame& there, const Frame& back, int x, int y);
Pixel flowLayer(const std::vector<float>& p, const Frame& state, const Frame& picture, int x, int y);
Pixel flowBlend(const std::vector<float>& p, const Frame& state, const Frame& b, const Frame& a, int x, int y);

} // namespace EffectKernels
