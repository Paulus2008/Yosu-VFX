#pragma once

#include "Signal/SignalLimit.h"

#include <cstdint>
#include <string>
#include <vector>

// One texture an OpenColorIO GPU shader samples (1D/2D tables are declared
// as sampler2D, 3D LUTs as sampler3D). Pure data, no OCIO dependency.
struct ColorGpuTexture {
    unsigned binding = 0;
    std::string samplerName;
    int width = 0;
    int height = 1;
    int depth = 1;      // > 1: 3D LUT (width = height = depth = edge length)
    int channels = 1;   // 1 (red) or 3 (rgb)
    bool linear = true; // linear or nearest filtering
    std::vector<float> values;

    bool is3D() const { return depth > 1; }
};

// One stage of the colour pipeline as OpenColorIO's own GPU shader in GLSL
// for Vulkan: exact (analytic ops such as the ACES 2.0 output transform stay
// analytic; only ops OCIO itself evaluates through tables use textures).
// The stage's resources live in its own descriptor set: the uniform buffer
// at binding 0, textures from binding 1.
struct ColorGpuStage {
    bool identity = true;
    std::string functionName;   // vec4 functionName(vec4 rgba)
    std::string shaderText;     // declarations and the function
    unsigned descriptorSet = 0;
    std::vector<std::uint8_t> uniformBuffer; // std140 contents; empty = none
    std::vector<ColorGpuTexture> textures;
};

// Input -> working and working -> output (display/view or target space).
struct ColorGpuProgram {
    ColorGpuStage toWorking;
    ColorGpuStage toOutput;
    SignalLimiter limiter; // after toOutput

    bool isIdentity() const { return toWorking.identity && toOutput.identity; }
};
