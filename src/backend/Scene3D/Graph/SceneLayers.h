#pragma once

#include "SceneRecipe.h"

#include <array>
#include <optional>
#include <string_view>

// What a Render 3D hands on beside its picture, by the names and channels a
// multi-layer EXR gives the same thing. The graph, its panels and the export
// know these layers from here alone; from then on they are layers like any other.
struct SceneLayerInfo {
    SceneLayer layer = SceneLayer::Depth;
    const char* name = "";
    std::array<const char*, 4> channels{"", "", "", ""}; // "" = not stored
};

inline constexpr std::array<SceneLayerInfo, SceneLayerCount - 1> SceneLayers{{
    {SceneLayer::Depth, "depth", {"Z", "", "", ""}},
    {SceneLayer::Normal, "normal", {"X", "Y", "Z", ""}},
    {SceneLayer::NormalView, "normalView", {"X", "Y", "Z", ""}},
    {SceneLayer::Position, "position", {"X", "Y", "Z", ""}},
    {SceneLayer::Velocity, "velocity", {"X", "Y", "", ""}},
}};

constexpr const SceneLayerInfo* sceneLayerNamed(std::string_view name) noexcept {
    for (const SceneLayerInfo& info : SceneLayers) {
        if (name == info.name) {
            return &info;
        }
    }
    return nullptr;
}
