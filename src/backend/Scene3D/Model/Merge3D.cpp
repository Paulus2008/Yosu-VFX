#include "Merge3D.h"

#include <algorithm>

Scene3D mergeScenes(const std::vector<Merge3DInput>& inputs, const CameraSelection& cameras,
                    std::vector<std::string>* renamed) {
    Scene3D merged;
    std::size_t nodes = 0;
    for (const Merge3DInput& input : inputs) {
        nodes += input.scene ? input.scene->nodeCount() + (input.groupName.empty() ? 0 : 1) : 0;
    }
    merged.parent.reserve(nodes);
    merged.kind.reserve(nodes);
    merged.payload.reserve(nodes);
    merged.local.reserve(nodes);
    merged.name.reserve(nodes);

    // Active camera of each input, as a row of the merged table.
    std::vector<std::int32_t> inputCamera(inputs.size(), -1);
    for (std::size_t i = 0; i < inputs.size(); ++i) {
        const Scene3D* scene = inputs[i].scene;
        if (!scene) {
            continue;
        }
        if (!merged.fog) {
            merged.fog = scene->fog;
        }
        Scene3D renumbered;
        if (!scene->files.empty() && !merged.files.empty()) {
            renumbered = *scene;
            renumbered.moveFiles(static_cast<std::int32_t>(merged.files.size()));
            scene = &renumbered;
        }
        merged.files.insert(merged.files.end(), scene->files.begin(), scene->files.end());
        std::int32_t root = -1;
        Mat4 rootMatrix = inputs[i].offset;
        if (!inputs[i].groupName.empty()) {
            root = merged.addGroup(inputs[i].groupName, inputs[i].offset);
            rootMatrix = Mat4::identity();
        }
        const auto nodeOffset = static_cast<std::int32_t>(merged.nodeCount());
        const auto meshOffset = static_cast<std::int32_t>(merged.meshes.size());
        const auto cameraOffset = static_cast<std::int32_t>(merged.cameras.size());
        const auto lightOffset = static_cast<std::int32_t>(merged.lights.size());
        const auto simulationOffset = static_cast<std::int32_t>(merged.simulations.size());
        merged.simulations.insert(merged.simulations.end(), scene->simulations.begin(), scene->simulations.end());
        for (std::size_t s = static_cast<std::size_t>(simulationOffset); s < merged.simulations.size(); ++s) {
            for (std::vector<SurfaceMaterial>& look : merged.simulations[s].looks) {
                for (SurfaceMaterial& material : look) {
                    material.projection.projector += material.projection.projector >= 0 ? static_cast<std::int32_t>(merged.projectors.size()) : 0;
                }
            }
        }
        const auto cardOffset = static_cast<std::int32_t>(merged.cards.size());
        merged.meshes.insert(merged.meshes.end(), scene->meshes.begin(), scene->meshes.end());
        const auto firstProjector = static_cast<std::int32_t>(merged.projectors.size());
        const auto adopt = [firstProjector](SurfaceMaterial& material) {
            material.projection.projector += material.projection.projector >= 0 ? firstProjector : 0;
        };
        merged.materials.insert(merged.materials.end(), scene->materials.begin(), scene->materials.end());
        std::for_each(merged.materials.begin() + meshOffset, merged.materials.end(), adopt);
        merged.parts.insert(merged.parts.end(), scene->parts.begin(), scene->parts.end());
        for (std::size_t m = static_cast<std::size_t>(meshOffset); m < merged.parts.size(); ++m) {
            std::for_each(merged.parts[m].begin(), merged.parts[m].end(), adopt);
        }
        merged.projectors.insert(merged.projectors.end(), scene->projectors.begin(), scene->projectors.end());
        merged.cameras.insert(merged.cameras.end(), scene->cameras.begin(), scene->cameras.end());
        merged.lights.insert(merged.lights.end(), scene->lights.begin(), scene->lights.end());
        merged.cards.insert(merged.cards.end(), scene->cards.begin(), scene->cards.end());
        std::for_each(merged.cards.begin() + cardOffset, merged.cards.end(),
                      [&adopt](SceneCard& card) { adopt(card.material); });
        for (std::size_t n = 0; n < scene->nodeCount(); ++n) {
            const std::int32_t parent = scene->parent[n];
            const bool isRoot = parent < 0;
            merged.parent.push_back(isRoot ? root : parent + nodeOffset);
            merged.kind.push_back(scene->kind[n]);
            std::int32_t payload = scene->payload[n];
            switch (scene->kind[n]) {
            case SceneNodeKind::Group:
            case SceneNodeKind::Solid: break;
            case SceneNodeKind::Mesh: payload += meshOffset; break;
            case SceneNodeKind::Camera: payload += cameraOffset; break;
            case SceneNodeKind::Light: payload += lightOffset; break;
            case SceneNodeKind::Card: payload += cardOffset; break;
            case SceneNodeKind::Simulation: payload += simulationOffset; break;
            }
            merged.payload.push_back(payload);
            merged.local.push_back(isRoot && root < 0 ? rootMatrix * scene->local[n] : scene->local[n]);
            merged.name.push_back(scene->name[n]);
        }
        for (ScenePlacement placement : scene->placements) {
            placement.first += nodeOffset;
            placement.parent = inputs[i].offset * placement.parent;
            merged.placements.push_back(placement);
        }
        if (scene->activeCamera >= 0) {
            inputCamera[i] = scene->activeCamera + nodeOffset;
        }
    }
    merged.makeNamesUnique();

    std::int32_t active = -1;
    switch (cameras.mode) {
    case CameraSelection::Mode::FirstInput: break;
    case CameraSelection::Mode::Input:
        if (cameras.input >= 0 && static_cast<std::size_t>(cameras.input) < inputCamera.size()) {
            active = inputCamera[static_cast<std::size_t>(cameras.input)];
        }
        break;
    case CameraSelection::Mode::ByName: {
        const std::int32_t row = merged.find(cameras.name);
        if (row >= 0 && merged.kind[static_cast<std::size_t>(row)] == SceneNodeKind::Camera) {
            active = row;
        }
        break;
    }
    }
    for (std::size_t i = 0; active < 0 && i < inputCamera.size(); ++i) {
        active = inputCamera[i];
    }
    merged.activeCamera = active;
    if (renamed) {
        *renamed = merged.name;
    }
    return merged;
}
