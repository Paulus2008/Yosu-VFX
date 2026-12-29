#pragma once

#include "backend/Scene3D/Render/SceneFrameData.h"

#include <cstdint>
#include <vector>

// What a part of the picture has to look at, found on the CPU in one pass over the
// lights and volumes (Shaders/Scene3D/lists.glsl reads it): any number of them costs a
// pixel only those that are near it.
namespace SceneClusters {

inline constexpr int Across = 16;
inline constexpr int Down = 9;
inline constexpr int Slices = 24;
// So many lights are simply all looked at, each as far as it goes.
inline constexpr std::size_t FewLights = 32;
inline constexpr std::size_t FewVolumes = 4;
// What all lights of a crowd together may lack at most, on a white surface.
inline constexpr float Unseen = 1.0F / 32.0F;

// Gives each light of a crowd its reach and writes the lights of every cluster to
// SceneFrameData::lists; with few of them it does nothing.
void addLights(SceneFrameData* frame);

// The volumes behind each tile, appended to `lists`; `worlds`: from the unit cube of
// each volume. Returns where it begins, -1: all of them for every tile.
std::int32_t addVolumes(const SceneFrameData& frame, const std::vector<Mat4>& worlds, std::vector<std::uint32_t>* lists);

} // namespace SceneClusters
