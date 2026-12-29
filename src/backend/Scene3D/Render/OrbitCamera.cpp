#include "OrbitCamera.h"

#include "backend/Simulation/SimulationRecipe.h"

#include <algorithm>
#include <cmath>

namespace {

constexpr float Radians = 3.14159265358979F / 180.0F;

void include(const Vec3& point, Vec3* minimum, Vec3* maximum, bool* any) {
    if (!*any) {
        *minimum = *maximum = point;
        *any = true;
        return;
    }
    minimum->x = std::min(minimum->x, point.x);
    minimum->y = std::min(minimum->y, point.y);
    minimum->z = std::min(minimum->z, point.z);
    maximum->x = std::max(maximum->x, point.x);
    maximum->y = std::max(maximum->y, point.y);
    maximum->z = std::max(maximum->z, point.z);
}

} // namespace

Vec3 OrbitCamera::eye() const {
    const float yaw = yawDegrees * Radians;
    const float pitch = pitchDegrees * Radians;
    const Vec3 offset{std::cos(pitch) * std::sin(yaw), std::sin(pitch), std::cos(pitch) * std::cos(yaw)};
    return target + offset * distance;
}

Mat4 OrbitCamera::world() const {
    return lookAtWorld(eye(), target, {0.0F, 1.0F, 0.0F});
}

void OrbitCamera::orbit(float yawDelta, float pitchDelta) {
    yawDegrees = std::fmod(yawDegrees + yawDelta, 360.0F);
    pitchDegrees = std::clamp(pitchDegrees + pitchDelta, -89.0F, 89.0F);
}

void OrbitCamera::pan(float dx, float dy, float slopeTop) {
    const Mat4 camera = world();
    const Vec3 right = normalized(transformVector(camera, {1.0F, 0.0F, 0.0F}));
    const Vec3 up = normalized(transformVector(camera, {0.0F, 1.0F, 0.0F}));
    // One view height at the target is 2 * slope * distance metres.
    const float metres = 2.0F * std::max(slopeTop, 1e-4F) * distance;
    target = target - right * (dx * metres) + up * (dy * metres);
}

void OrbitCamera::dolly(float steps) {
    distance = std::clamp(distance * std::pow(0.85F, steps), 0.01F, 1.0e6F);
}

void OrbitCamera::frame(const Vec3& minimum, const Vec3& maximum, float slopeTop) {
    target = (minimum + maximum) * 0.5F;
    const float radius = std::max(0.5F * length(maximum - minimum), 0.05F);
    distance = std::clamp(1.3F * radius / std::max(slopeTop, 1e-3F) + radius, 0.1F, 1.0e6F);
}

bool sceneBounds(const Scene3D& scene, const std::vector<Mat4>& world, Vec3* minimum, Vec3* maximum) {
    bool any = false;
    for (std::size_t i = 0; i < scene.nodeCount() && i < world.size(); ++i) {
        const std::size_t payload = static_cast<std::size_t>(std::max(scene.payload[i], 0));
        switch (scene.kind[i]) {
        case SceneNodeKind::Mesh: {
            const MeshData* mesh = scene.meshes[payload].get();
            if (!mesh || mesh->indices.empty()) {
                break;
            }
            for (int corner = 0; corner < 8; ++corner) {
                const Vec3 local{(corner & 1) ? mesh->boundsMax.x : mesh->boundsMin.x,
                                 (corner & 2) ? mesh->boundsMax.y : mesh->boundsMin.y,
                                 (corner & 4) ? mesh->boundsMax.z : mesh->boundsMin.z};
                include(transformPoint(world[i], local), minimum, maximum, &any);
            }
            break;
        }
        case SceneNodeKind::Card: {
            const float half = 0.5F * scene.cards[payload].aspect;
            for (const float x : {-half, half}) {
                for (const float y : {-0.5F, 0.5F}) {
                    include(transformPoint(world[i], {x, y, 0.0F}), minimum, maximum, &any);
                }
            }
            break;
        }
        case SceneNodeKind::Camera:
        case SceneNodeKind::Light:
            include(transformPoint(world[i], {}), minimum, maximum, &any);
            break;
        case SceneNodeKind::Simulation: {
            Vec3 low;
            Vec3 high;
            if (simulationBounds(scene.simulations[payload], &low, &high)) {
                for (int corner = 0; corner < 8; ++corner) {
                    include(transformPoint(world[i], {(corner & 1) ? high.x : low.x, (corner & 2) ? high.y : low.y,
                                                      (corner & 4) ? high.z : low.z}),
                            minimum, maximum, &any);
                }
            }
            break;
        }
        case SceneNodeKind::Group:
        case SceneNodeKind::Solid: break;
        }
    }
    return any;
}
