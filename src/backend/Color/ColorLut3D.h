#pragma once

#include "Signal/VideoSignal.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <memory>
#include <vector>

// Maps the values entering a LUT stage onto the lattice domain [0, 1].
// A 3D LUT can only sample a bounded cube; the shaper decides which range
// of the (unbounded) input that cube covers, so values above 1.0 are not
// clipped:
//  - Linear: [minimum, maximum] maps linearly (display-referred or log
//    encoded inputs, which live roughly in [0, 1] but may overshoot).
//  - Log2: [2^minimum, 2^maximum] maps logarithmically (scene-linear
//    inputs: highlights, HDR, glow; equal precision per exposure stop).
struct ColorLutShaper {
    enum class Kind {
        Linear = 1,
        Log2 = 2
    };

    Kind kind = Kind::Linear;
    float minimum = 0.0F;
    float maximum = 1.0F;

    // Lattice coordinate in [0, 1] (clamped only at the domain edges).
    float encode(float value) const {
        const float range = maximum - minimum;
        float coordinate = 0.0F;
        if (kind == Kind::Log2) {
            coordinate = (std::log2(std::max(value, std::exp2(minimum))) - minimum) / range;
        } else {
            coordinate = (value - minimum) / range;
        }
        return std::clamp(coordinate, 0.0F, 1.0F);
    }
    // Input value at lattice coordinate `coordinate` (inverse of encode).
    float decode(float coordinate) const {
        const float value = minimum + coordinate * (maximum - minimum);
        return kind == Kind::Log2 ? std::exp2(value) : value;
    }

    // Defaults of the pipeline: 22 stops around scene-linear 0.18 grey
    // (2^-12 .. 2^10 = 0.00024 .. 1024), and an extended display range
    // with headroom for super-whites and log overshoot.
    static ColorLutShaper sceneLinear() { return {Kind::Log2, -12.0F, 10.0F}; }
    static ColorLutShaper encoded() { return {Kind::Linear, -0.125F, 1.5F}; }
};

// A baked color transform: size^3 RGB lattice points over the shaped input
// domain. Red varies fastest, then green, then blue (the layout of a 3D
// texture with x = red). Pure data: consumers such as the Vulkan render core
// need neither OpenColorIO nor ColorManagement.
struct ColorLut3D {
    static constexpr int DefaultSize = 65;
    // Export: the lattice is interpolated in float (tetrahedral) on the GPU,
    // so a denser lattice is the only thing that brings it closer to the
    // exact CPU transform.
    static constexpr int ExportSize = 129;

    int size = 0;
    std::vector<float> rgb;
    ColorLutShaper shaper;

    bool isValid() const {
        const std::size_t points = static_cast<std::size_t>(size) * size * size;
        return size >= 2 && rgb.size() == points * 3;
    }
};

// The color pipeline in GPU form, two stages around the effect stack:
//
//   decoded media (input encoding)
//     -> toWorking  (input colour space -> working colour space)
//     -> effects / compositing  (working space, float, unclamped)
//     -> toOutput   (working -> display/view in the viewer, or
//                    working -> target colour space in the export)
//
// A null stage is the identity and is skipped (no clamp, no sampling).
// Both stages share one lattice size.
struct ColorPipelineLuts {
    std::shared_ptr<const ColorLut3D> toWorking;
    std::shared_ptr<const ColorLut3D> toOutput;
    // What the codes after toOutput are, and the light the view is made for.
    VideoSignal output;
    float outputPeakNits = VideoSignal::WhiteNits;

    bool isIdentity() const { return !toWorking && !toOutput; }
};
