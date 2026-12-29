#pragma once

#include "CameraGeometry.h"
#include "CameraTrackData.h"

#include <array>
#include <cstdint>
#include <vector>

// How a Camera 3D reads a Camera Tracker (3D) on its Track input: the one
// narrow interface between the tracking data and the scene graph. The
// compiler (EffectStack) calls it with the camera's values at the frame
// and the package; only the resulting numbers enter the recipe row.
namespace CameraTrackBinding {

// The camera's scene values (SceneValues layout: transform block and
// optics, normalised) driven by the solved `frame` of `data`:
//  - Follow (CameraTrackModeValues::Follow): the tracked pose replaces the
//    transform (rotation in the camera's own rotation order, scale 1, no
//    pivot);
//  - Offset: tracked pose * the camera's own transform (an offset in the
//    tracked camera's space, pivot included);
// in both the focal length is set so the camera's horizontal field of view
// (its own filmback and gate fit at `pictureAspect`) equals the tracked
// one. Values outside the scene block are kept.
std::vector<float> trackedCameraValues(std::vector<float> camera, const CameraTrackData& data,
                                       const CameraTrackFrame& frame, int mode, float pictureAspect);

// Horizontal field of view (degrees) of a solved frame on the analysed plate.
double horizontalFieldOfView(const CameraTrackData& data, const CameraTrackFrame& frame);

// Bake to Keyframes: per solved frame the Follow values of translate X/Y/Z,
// rotate X/Y/Z (continuous: each frame's Euler angles are the equivalent
// closest to the previous frame's) and the focal length.
struct BakedFrame {
    std::int64_t frame = 0;
    float values[7] = {}; // tx, ty, tz, rx, ry, rz, focal
};
std::vector<BakedFrame> bakedFrames(const std::vector<float>& camera, const CameraTrackData& data,
                                    float pictureAspect);
// The value indices of BakedFrame::values in the camera's layout.
const std::vector<int>& bakedValueIndices();

// The solved lens distortion of the package (k1, k2, p1, p2) as Render 3D
// applies it (SceneRecipeNode::lens, LensDistortion); all zero without one.
std::array<float, 4> lensDistortion(const CameraTrackData& data);

// --- a 3D Track input: what moves with an object or with the shot ---------

// A rigid placement: x -> rotation * x + position.
struct Placement {
    CameraGeometry::M3 rotation;
    CameraGeometry::V3 position;
    Placement operator*(const Placement& inner) const;
    Placement inverse() const;
};
// Where a Camera 3D (its scene values) stands; without one, the camera Render
// 3D uses then.
Placement placementOf(const std::vector<float>& camera);
Placement defaultCameraPlacement();
// Where a solved camera stands in the world it was solved in.
Placement placementOf(const CameraTrackFrame& frame);

// The transform block (SceneValues::TransformFloats) of a Transform 3D row that
// places its input by `placement`.
std::vector<float> transformValues(const Placement& placement);

// The lens of a Camera 3D as the solver takes it, for a picture of
// `pictureAspect`; `distortion` as SceneRecipeNode::lens.
CameraLens lensOf(const std::vector<float>& camera, const std::array<float, 4>& distortion, float pictureAspect);

} // namespace CameraTrackBinding
