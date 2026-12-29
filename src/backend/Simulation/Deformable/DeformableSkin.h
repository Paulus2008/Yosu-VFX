#pragma once

#include "DeformableModel.h"

#include "backend/Simulation/SimulationMeshes.h"

#include <vector>

// What is seen of the objects of `model` in the state `floats` (DeformableModel::stateFloats):
// cloth and soft bodies as their own meshes, bent with them, ropes as pipes. `content` names
// the state for who keeps meshes, `frameSeconds` is the time until `next`.
std::vector<DeformedMesh> skinned(const DeformableModel& model, const float* floats, double frameSeconds, std::uint64_t content);
