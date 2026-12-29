#pragma once

#include "TransitionKind.h"
#include "backend/Effects/Kernels/KernelFrame.h"
#include "backend/Effects/Stack/EffectChain.h"

#include <QSize>

#include <vector>

// How two layers meet: the parameters of the kernel Mix and its CPU reference
// (Shaders/Effects/transition.glsl is the same math on the GPU). Premultiplied
// inside, straight alpha outside, unclamped. All lengths follow the picture, so
// a transition looks alike at every size.
namespace TransitionProgram {

enum Parameter : int {
    Weight = 0,   // share of the second layer, for the dissolve
    Kind = 1,     // TransitionKind
    Progress = 2, // share of the incoming clip, 0..1
    Incoming = 3, // the second layer is the incoming one (0/1)
    DirectionX = 4, // unit vector, y down
    DirectionY = 5,
    Softness = 6, // px
    Border = 7,   // px
    Colour = 8,   // r g b of the border, the dip, the light
    Blur = 11,    // open shutter as a share of the whole transition
    Amount = 12,  // 0..1, TransitionShape::amount
    Swell = 13,   // sin(pi * progress): how far it is from both pictures
    Depth = 14,   // of the zoom, as a logarithm
    Floats = 15
};

// The incoming clip moves in along `turn` (degrees, clockwise) from its usual
// direction; `step`: progress of the transition per frame.
std::vector<float> parameters(const TransitionStyle& style, float weight, bool secondaryIncoming, float step);

// How far beside a pixel a layer is read, in pixels; none: anywhere.
struct Reach {
    bool anywhere = false;
    int across = 0;
    int down = 0;
};
Reach reachOf(const float* parameters, const QSize& size);

// One pixel. `a` = primary, `b` = secondary, straight alpha, of one size.
EffectKernels::Pixel mix(const std::vector<float>& parameters, const EffectKernels::Frame& a, const EffectKernels::Frame& b, int x, int y);

// The morph cut is no Mix: a chain over the primary, with the secondary as its
// media slot 0, that follows the motion between the two (OpticalFlow).
bool isMorph(const std::vector<float>& parameters) noexcept;
EffectChain morph(const std::vector<float>& parameters, const QSize& size);

} // namespace TransitionProgram
