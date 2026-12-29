#pragma once

#include "RigidWorld.h"

#include "backend/Scene3D/Import/SceneAssetCache.h"
#include "backend/Simulation/SimulationRecipe.h"

#include <vector>

// What the nodes of a simulation say, as a world and what drives it from step to step.
class RigidScene final {
public:
    // `assets`: files of meshes; outlives this.
    RigidScene(SceneAssetCache& assets, const SceneImportOptions& import) : assets_(assets), import_(import) {}

    // The world of `recipe`; `first` is its moment at step 0. No objects: nothing falls.
    RigidWorldSetup setup(const SimulationRecipe& recipe, const SimulationMoment& first);
    // Of the step to `moment`, `step` of them after the first.
    RigidDrive drive(const SimulationRecipe& recipe, const SimulationMoment& moment, std::int32_t step);

private:
    struct Geometry {
        std::vector<RigidPart> parts;
        std::vector<std::int32_t> bodies; // ScenePart::body of each
    };
    Geometry geometryOf(const std::shared_ptr<const SceneRecipe>& recipe) const;

    struct Row { // of the world
        std::int32_t object = 0; // of SimulationMoment::Rigid
        std::int32_t part = 0;   // that carries it along
        Mat4 back;               // of the world of that part at rest, inverted
    };
    SceneAssetCache& assets_;
    SceneImportOptions import_;
    std::vector<Row> rows_;
};
