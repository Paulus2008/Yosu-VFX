#pragma once

#include "Scene3D.h"

#include <string>
#include <vector>

// One input of a merge: a sub-scene and the transform placed above it.
struct Merge3DInput {
    const Scene3D* scene = nullptr;
    Mat4 offset;           // applied to the input's root nodes
    std::string groupName; // non-empty: the input goes below a new group node of this name
};

// Which camera renders the merged scene.
struct CameraSelection {
    enum class Mode : std::uint8_t {
        FirstInput = 0, // the active camera of the first input that has one
        Input = 1,      // the active camera of input `input`
        ByName = 2      // the camera node called `name` (after renaming: its new name)
    };
    Mode mode = Mode::FirstInput;
    int input = 0;
    std::string name;
};

// Merge3D: concatenates the node tables of all inputs into one scene. Rows
// keep their relative order, so the result is topologically sorted again;
// parents and payload rows are offset, meshes are shared (pointers, no
// vertex copies). Name conflicts are resolved by suffixing later nodes
// (`cube`, `cube_1`); `renamed` (optional) receives the final name of every
// node in input order. The active camera follows `cameras`; if the chosen
// input has none, the first input with a camera wins, else there is none.
Scene3D mergeScenes(const std::vector<Merge3DInput>& inputs, const CameraSelection& cameras = {},
                    std::vector<std::string>* renamed = nullptr);
