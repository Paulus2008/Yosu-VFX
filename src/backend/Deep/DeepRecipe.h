#pragma once

#include "backend/Scene3D/Graph/SceneRecipe.h"

#include <array>
#include <cstdint>
#include <string>
#include <vector>

// One step of a deep graph. Samples keep their distance unless the step says
// otherwise; pixels of A give the raster, B is fitted to it.
enum class DeepOp : std::uint8_t {
    Scene,   // what a Render 3D sees. sources: a chain of nothing but its scene
    File,    // the samples of a deep EXR. sources: its layer "deep"
    Picture, // one sample per pixel. sources: colours, distances. values: DeepPictureValues
    Place,   // values: DeepPlaceValues. sources: where each pixel comes from (u, v), or none
    Merge,   // A and B
    Holdout, // A where B does not cover it
    Grade,   // values: DeepGradeValues. from, to: colour spaces
    Recolor, // sources: a picture whose colours the samples get. values[0]: its alpha too
    Crop     // values: near, far
};

namespace DeepPictureValues {
inline constexpr std::size_t Offset = 0;    // added to the distance, metres
inline constexpr std::size_t Thickness = 1; // 0 = a surface
} // namespace DeepPictureValues
namespace DeepPlaceValues {
inline constexpr std::size_t Right = 0; // shares of the picture
inline constexpr std::size_t Up = 1;
inline constexpr std::size_t Scale = 2; // of the distance, then
inline constexpr std::size_t Offset = 3;
inline constexpr std::size_t Size = 4; // of the picture, about its middle
} // namespace DeepPlaceValues
namespace DeepGradeValues { // on straight colours
inline constexpr std::size_t Gain = 0;    // r g b
inline constexpr std::size_t Lift = 3;    // r g b
inline constexpr std::size_t Power = 6;   // r g b, 1 / gamma
inline constexpr std::size_t Matrix = 9;  // rows: saturation and hue
inline constexpr std::size_t Count = 18;
} // namespace DeepGradeValues

struct DeepRecipeNode {
    DeepOp op = DeepOp::Merge;
    std::array<std::int32_t, 2> inputs{-1, -1};  // rows of earlier nodes
    std::array<std::int32_t, 2> sources{-1, -1}; // rows of DeepRecipe::pictures
    std::array<float, DeepGradeValues::Count> values{};
    float constantDistance = 0.0F; // Picture: while compiling, instead of a second source
    std::string from; // both set: a conversion after the grade
    std::string to;

    // A Grade that only converts the colours of row `input`.
    static DeepRecipeNode conversion(std::int32_t input, std::string from, std::string to);
};

// A deep graph as plain data (what EffectMediaRequest::deep hands to the host):
// nodes in topological order, the last one is the result. The samples only ever
// exist on the GPU (RenderCore/Deep) and in files.
struct DeepRecipe {
    std::vector<DeepRecipeNode> nodes;
    std::vector<ScenePictureSource> pictures;
    std::uint64_t hash = 0;

    void finalize();
};
