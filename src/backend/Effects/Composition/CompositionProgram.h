#pragma once

#include "FrameComposition.h"
#include "PixelRegion.h"

#include <QSize>

#include <array>
#include <vector>

// Kernels of working_effects.comp outside EffectKernel: the composition's own.
namespace CompositionKernel {
inline constexpr int ToWorking = 0;
inline constexpr int Mix = 9;
inline constexpr int Fit = 10;
inline constexpr int MediaTransform = 29; // MediaSource with a folded Transform
inline constexpr int Table = 56;     // a table (EffectMediaRequest) from the parameters into a picture (VulkanEffectProcessor)
} // namespace CompositionKernel

// The input pictures of a composition, as far as the program depends on them.
struct CompositionInputs {
    struct Picture {
        QSize size;             // empty = not there: transparent
        bool toWorking = false; // needs stage 0 (kernel ToWorking) first
    };
    Picture primary;
    Picture secondary; // empty: the composition runs without its second layer
    std::vector<Picture> primaryMedia;
    std::vector<Picture> secondaryMedia;
};

// A FrameComposition as a straight list of dispatches over numbered values:
// the stack operations of the chains (hold, recall, store) are resolved, and
// steps nothing reads are gone. Every value is written by one step. Pure data
// without Vulkan; CompositionPlan decides where the values live,
// VulkanEffectProcessor runs it.
struct CompositionProgram {
    static constexpr int MaximumInputs = 3;

    struct Step {
        int kernel = 0;
        int parameters = 0; // first float in `parameters`
        int parameterCount = 0;
        std::array<int, MaximumInputs> inputs{-1, -1, -1}; // bindings 0, 4, 5; -1 = not read
        int output = -1;
        // Steps with the same number render one cacheable mask (never the
        // result: the caller gets an image of its own).
        int maskRun = -1;
    };

    // Values 0 .. externalCount() - 1 are the inputs: primary, secondary,
    // primaryMedia, secondaryMedia. The others are written by the steps.
    int externalCount() const noexcept { return externals; }
    bool isExternal(int value) const noexcept { return value < externals; }

    std::vector<Step> steps;
    std::vector<float> parameters;
    std::vector<QSize> sizes; // of each value
    int externals = 0;
    int result = 0; // value of the finished picture; external = nothing to do
    bool valid = true; // false: a chain reads a held picture that is not there

    static CompositionProgram build(const FrameComposition& composition, const CompositionInputs& inputs);

    // Pixels of input `index` (0..2) that `step` reads to write `target`.
    PixelRegion inputRegion(const Step& step, int index, const PixelRegion& target) const;
};
