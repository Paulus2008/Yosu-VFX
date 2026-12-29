#pragma once

#include "backend/Scene3D/Math/Matrix4.h"
#include "backend/Scene3D/Model/Scene3D.h"

#include <array>
#include <cstdint>
#include <optional>
#include <utility>
#include <vector>

// Gizmos of the Simplified View: picking scene nodes and turning a drag on
// a handle into edits of the node's transform values (the transform block
// of SceneParameters.h). Pure math, no Qt, no GPU; the viewport draws and
// feeds mouse positions, the effect graph applies the edits like any
// parameter edit (keyframe rules included).
//
// Every handle edits exactly the channels it names, in the space they live
// in, so an edit is one clean value (and one key):
//  - Translate: arrows along the node's parent axes (Translate X / Y / Z);
//    the centre moves in the view plane (all three).
//  - Rotate: one ring per Euler channel, around the axis that channel
//    really turns about for the node's rotation order (gimbal rings).
//  - Scale: handles along the node's own axes (Scale X / Y / Z); the
//    centre changes Uniform Scale.
//
// Screen positions are pixels of a view `width` x `height`, y down.

enum class GizmoMode : std::uint8_t { Translate = 0, Rotate = 1, Scale = 2 };
enum class GizmoHandle : std::int8_t { None = -1, X = 0, Y = 1, Z = 2, Centre = 3 };

struct GizmoView {
    Mat4 viewProjection;
    Vec3 eye;
    int width = 1;
    int height = 1;
};

struct ViewRay {
    Vec3 origin;
    Vec3 direction; // unit
};

// Where a node's gizmo sits and what its handles change.
struct GizmoFrame {
    Mat4 parentWorld;                // world matrix of the node's parent space
    Vec3 origin;                     // the node's pivot in world space
    std::array<Vec3, 3> translate{}; // world direction of Translate X / Y / Z (unit)
    std::array<Vec3, 3> rotate{};    // world axis Rotate X / Y / Z turns about (unit)
    std::array<Vec3, 3> scale{};     // world direction of the node's own X / Y / Z (unit)
    float length = 1.0F;             // handle length in world units
};

// `values`: a transform block in the space `parentWorld` (ScenePlacement::parent);
// the handles get a constant length of `pixels` on screen.
GizmoFrame gizmoFrame(const Mat4& parentWorld, const std::vector<float>& values, const GizmoView& view,
                      float pixels = 90.0F);

// The ray through screen point (x, y).
ViewRay viewRay(const GizmoView& view, float x, float y);
// Screen position of a world point; nullopt behind the camera.
std::optional<std::array<float, 2>> screenPoint(const GizmoView& view, const Vec3& point);

// A point of the rotate ring of `axis` (0..2) at `angle` radians.
Vec3 gizmoRingPoint(const GizmoFrame& frame, int axis, float angle);

GizmoHandle pickHandle(const GizmoFrame& frame, GizmoMode mode, const GizmoView& view, float x, float y);

// Scene node under (x, y), in two stages: the projected bounds as a coarse
// filter, then the nearest triangle the view ray hits (exact for concave
// and nested meshes). Cards by their projected quad, cameras and lights by
// their position (12 px, they win against meshes around them). The
// nearest to the camera wins. -1 = none.
std::int32_t pickNode(const Scene3D& scene, const std::vector<Mat4>& world, const GizmoView& view, float x,
                      float y);
// How far along `ray` the nearest mesh or card is; nullopt: there is none.
std::optional<float> surfaceAlong(const Scene3D& scene, const std::vector<Mat4>& world, const ViewRay& ray);
// The row of Scene3D::placements that holds `node`: the inner one, or the next
// one around `inside`; -1 = none.
std::int32_t placementOf(const Scene3D& scene, std::int32_t node, std::int32_t inside = -1);

// A drag on a handle, from press to release.
struct GizmoDrag {
    GizmoMode mode = GizmoMode::Translate;
    GizmoHandle handle = GizmoHandle::None;
    GizmoFrame frame;             // as at the press
    std::vector<float> values;    // the transform block at the press
    float startX = 0.0F;
    float startY = 0.0F;
    // Rotate: the angle turned so far (unwrapped) and the last screen angle.
    float turned = 0.0F;
    float lastAngle = 0.0F;
};

GizmoDrag beginDrag(const GizmoFrame& frame, GizmoMode mode, GizmoHandle handle, std::vector<float> values,
                    float x, float y, const GizmoView& view);
// The edits (value index, new value) for the mouse at (x, y); absolute
// values from the press, so a drag never accumulates rounding.
std::vector<std::pair<int, float>> dragEdits(GizmoDrag& drag, const GizmoView& view, float x, float y);
