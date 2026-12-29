#pragma once

#include "backend/Scene3D/Graph/SceneEvaluator.h"
#include "backend/Scene3D/Model/Camera3D.h"

#include <functional>
#include <memory>

// What the effect graph needs from the host to know the
// lens of the camera that renders while it compiles: the scene of a recipe (files through
// the host's shared asset cache, so nothing is imported twice) and the
// camera of scenes without one. Plain data plus one function; the app sets
// it from its 3D settings (MainWindow), the viewer and the export use the
// same one, so both distort alike.
struct SceneHost {
    std::function<SceneEvaluation(const SceneRecipe&)> evaluate;
    CameraOptics defaultCamera;

    static void setShared(std::shared_ptr<const SceneHost> host);
    // Null until the app set one.
    static std::shared_ptr<const SceneHost> shared();

    // The scene of `recipe` through the shared host; without one an empty
    // scene. `camera`: the default camera to use.
    static SceneEvaluation evaluateShared(const SceneRecipe& recipe, CameraOptics* camera);
};
