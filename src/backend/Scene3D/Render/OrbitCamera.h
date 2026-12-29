#pragma once

#include "backend/Scene3D/Math/Matrix4.h"
#include "backend/Scene3D/Model/Scene3D.h"

// The free camera of the viewer's simplified 3D view: it orbits a target
// (yaw about world Y, pitch above the ground plane), pans in the view
// plane and dollies towards the target. Plain math, no Qt: the widget only
// turns mouse deltas into these calls. The scene's own cameras are not
// touched (they are drawn as frustums).
struct OrbitCamera {
    Vec3 target{0.0F, 0.0F, 0.0F};
    float distance = 8.0F;   // metres, > 0
    float yawDegrees = 35.0F;
    float pitchDegrees = 25.0F; // clamped to (-89, 89)

    Vec3 eye() const;
    // Camera world matrix (looks at the target, Y up).
    Mat4 world() const;
    void orbit(float yawDelta, float pitchDelta);
    // Moves target and eye in the view plane by a fraction of the view
    // height (dx, dy in view heights; +x right, +y down on screen).
    void pan(float dx, float dy, float slopeTop);
    // steps > 0 moves closer (each step 15 %).
    void dolly(float steps);
    // Shows the box [minimum, maximum] whole for a view with this slope.
    void frame(const Vec3& minimum, const Vec3& maximum, float slopeTop);
};

// World-space bounds of what the simplified view shows: mesh bounds, card
// corners, camera and light positions. False for an empty scene.
bool sceneBounds(const Scene3D& scene, const std::vector<Mat4>& world, Vec3* minimum, Vec3* maximum);
