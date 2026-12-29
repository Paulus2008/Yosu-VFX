#pragma once

#include "SceneParameters.h"

#include <cstdint>
#include <vector>

// The rules of the three managers that dock below a Render 3D node (Mesh,
// Light and Camera Manager, SceneOp::*Manager). Plain C++ (no Qt), so the
// rules are tested without the effect graph.
//
// A manager has a list of slots (its input ports, one generator each: Mesh 3D,
// Light 3D or Camera 3D; there is always a free one at the end). The graph compiler (EffectStack) resolves a
// docked manager per frame: it keeps the slots these rules let through,
// rewrites each generator's values with applyManager() and adds them to
// the recipe as ordinary rows. Managers therefore never reach the scene
// evaluator, the hash only sees what is really rendered, and an unused
// camera (another slot, another range) costs nothing and does not change
// the cache key.

// A camera body: filmback and pixel aspect (the lens stays the camera's).
// Presets only; there is no user library of profiles.
struct CameraProfile {
    const char* name;
    float filmbackWidthMm;
    float filmbackHeightMm;
    float pixelAspect;
};
// The presets of the Profile choice; [0] "From camera" changes nothing.
const std::vector<CameraProfile>& cameraProfiles();

// True if slot `slot` of the manager is switched on (Mesh: Visible, Light
// and Camera: On). False for other ops and slots out of range.
bool managerSlotOn(SceneOp manager, const std::vector<float>& values, int slot);

// The Camera Manager slot that films `frame` (clip source frame, like
// keyframes): the first slot that is on, usable (bit `slot` of
// `usableSlots`: a Camera 3D wired and enabled) and whose [Start, End]
// contains the frame. Overlaps go to the lower slot. -1 = a gap: no camera
// is defined there, the render shows no picture (no fallback to another
// camera or to the default camera).
int activeCameraSlot(const std::vector<float>& values, std::int64_t frame, std::uint64_t usableSlots);

// Rewrites the values of the generator in `slot` (its sceneParameters
// layout, keyframes applied) by the manager: Mesh Manager the shading
// override, Light Manager tint and master intensity, Camera Manager the
// profile of the slot. Values of other ops stay as they are.
void applyManager(SceneOp manager, const std::vector<float>& managerValues, int slot,
                  std::vector<float>* generatorValues);
