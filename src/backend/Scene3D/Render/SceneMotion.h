#pragma once

#include "backend/Scene3D/Graph/SceneRecipe.h"
#include "backend/Scene3D/Model/Scene3D.h"

// The scene while the shutter is open (Render3DOptions::MotionBlur). Times are frames
// from the one that is rendered.
namespace SceneMotion {

struct Shutter {
    float opens = 0.0F;
    float closes = 0.0F;
    bool isOpen() const noexcept { return closes > opens; }
    float moment(int index, int count) const { return opens + (closes - opens) * (static_cast<float>(index) + 0.5F) / static_cast<float>(count); }
};
Shutter shutterOf(const Render3DOptions& options);

// Turned on the shortest way, moved and scaled evenly; exact at 0 and 1, and goes on
// the same way outside of them.
Mat4 between(const Mat4& now, const Mat4& next, float share);

// `scene` on its way to `next`, which has the same rows: places, cameras, lights and
// materials. Meshes and pictures stay those of `scene`.
Scene3D sceneAt(const Scene3D& scene, const Scene3D& next, float share);

} // namespace SceneMotion
