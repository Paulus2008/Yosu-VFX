#pragma once

#include "SceneRecipe.h"

#include "backend/Scene3D/Import/SceneAssetCache.h"
#include "backend/Scene3D/Model/Scene3D.h"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

struct SceneEvaluation {
    // Never null (empty scene on errors). Its materials name pictures by the rows of
    // SceneRecipe::pictures and, behind them, of Scene3D::files.
    std::shared_ptr<const Scene3D> scene;
    // Combined version of every file the recipe loaded (0 = none): part of
    // the render cache key.
    std::uint64_t assetVersion = 0;
    // The scene of SceneRecipe::locks, in their order.
    struct Lock {
        std::int64_t frame = 0;
        std::shared_ptr<const Scene3D> scene;
    };
    std::vector<Lock> locks;
    std::vector<std::string> messages; // failed files, warnings
};

// Turns a recipe into a scene: generators make one-node scenes (a file
// becomes the imported hierarchy below a group carrying the node's
// transform), Transform3D moves its input's roots, Merge3D merges Main and
// Second (Second with its offset). A node with an open required input
// yields an empty scene; bypassed Transform/Merge pass Main on. Files are
// loaded through `assets` (shared, imported once).
// `Apart`: every letter of a text by itself, as bodies need them; else those that stand
// still are one mesh, which draws faster.
enum class SceneLetters : std::uint8_t { Together, Apart };
SceneEvaluation evaluateRecipe(const SceneRecipe& recipe, SceneAssetCache& assets,
                               const SceneImportOptions& importOptions, SceneLetters letters = SceneLetters::Together);

// Gives each card the width / height of its picture: `aspects` by picture row,
// 0 where a picture is not known (the card keeps what it has).
// The scenes of its locks follow.
void fitCards(const std::vector<float>& aspects, SceneEvaluation* evaluation);
// The same scene at another time: its cards as in `like`.
void fitCards(const Scene3D& like, SceneEvaluation* evaluation);
