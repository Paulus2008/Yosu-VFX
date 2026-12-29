#include "Gizmo.h"

#include "backend/Scene3D/Graph/SceneParameters.h"
#include "backend/Scene3D/Graph/SceneRecipe.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace {

constexpr float Pi = 3.14159265358979323846F;
constexpr float HandlePickPixels = 8.0F;
constexpr float CentrePickPixels = 10.0F;
constexpr float PointPickPixels = 12.0F;
constexpr int RingSegments = 64;

// The axes in the order they are applied (RotationOrder: XYZ = X first).
constexpr int OrderAxes[RotationOrderCount][3] = {{0, 1, 2}, {0, 2, 1}, {1, 0, 2},
                                                  {1, 2, 0}, {2, 0, 1}, {2, 1, 0}};

const Vec3 Unit[3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};

float valueAt(const std::vector<float>& values, int index, float fallback) {
    return static_cast<std::size_t>(index) < values.size() ? values[static_cast<std::size_t>(index)] : fallback;
}

// M * (x, y, z, w) -> homogeneous result.
std::array<float, 4> multiply(const Mat4& m, float x, float y, float z, float w) {
    std::array<float, 4> r{};
    for (int row = 0; row < 4; ++row) {
        r[static_cast<std::size_t>(row)] = m.at(row, 0) * x + m.at(row, 1) * y + m.at(row, 2) * z + m.at(row, 3) * w;
    }
    return r;
}

float distanceToSegment(float px, float py, const std::array<float, 2>& a, const std::array<float, 2>& b) {
    const float dx = b[0] - a[0];
    const float dy = b[1] - a[1];
    const float lengthSquared = dx * dx + dy * dy;
    float t = lengthSquared > 1e-12F ? ((px - a[0]) * dx + (py - a[1]) * dy) / lengthSquared : 0.0F;
    t = std::clamp(t, 0.0F, 1.0F);
    const float ex = a[0] + t * dx - px;
    const float ey = a[1] + t * dy - py;
    return std::sqrt(ex * ex + ey * ey);
}

// Parameter along the line (origin, unit direction) closest to the ray;
// nullopt when they are (nearly) parallel.
std::optional<float> closestOnLine(const Vec3& origin, const Vec3& direction, const ViewRay& ray) {
    const Vec3 w = origin - ray.origin;
    const float b = dot(direction, ray.direction);
    const float d = dot(direction, w);
    const float e = dot(ray.direction, w);
    const float denominator = 1.0F - b * b;
    if (denominator < 1e-6F) {
        return std::nullopt;
    }
    return (b * e - d) / denominator;
}

std::optional<Vec3> hitPlane(const ViewRay& ray, const Vec3& point, const Vec3& normal) {
    const float facing = dot(ray.direction, normal);
    if (std::fabs(facing) < 1e-6F) {
        return std::nullopt;
    }
    const float t = dot(point - ray.origin, normal) / facing;
    if (t < 0.0F) {
        return std::nullopt;
    }
    return ray.origin + ray.direction * t;
}

// Nearest hit of `ray` (world) with the triangles of `mesh` placed by
// `world`: the world distance along the ray, nullopt for a miss.
// Moller-Trumbore in mesh space (one inverse, no per-vertex transform).
std::optional<float> rayHitsMesh(const MeshData& mesh, const Mat4& world, const ViewRay& ray) {
    Mat4 toMesh;
    if (!invert(world, &toMesh)) {
        return std::nullopt;
    }
    const Vec3 origin = transformPoint(toMesh, ray.origin);
    const Vec3 direction = transformVector(toMesh, ray.direction); // not unit: t stays a world distance
    const std::size_t vertices = mesh.vertexCount();
    const auto point = [&mesh](std::uint32_t i) {
        return Vec3{mesh.positions[i * 3], mesh.positions[i * 3 + 1], mesh.positions[i * 3 + 2]};
    };
    float best = std::numeric_limits<float>::max();
    for (std::size_t t = 0; t + 2 < mesh.indices.size(); t += 3) {
        const std::uint32_t i0 = mesh.indices[t];
        const std::uint32_t i1 = mesh.indices[t + 1];
        const std::uint32_t i2 = mesh.indices[t + 2];
        if (i0 >= vertices || i1 >= vertices || i2 >= vertices) {
            continue;
        }
        const Vec3 p0 = point(i0);
        const Vec3 e1 = point(i1) - p0;
        const Vec3 e2 = point(i2) - p0;
        const Vec3 p = cross(direction, e2);
        const float determinant = dot(e1, p);
        if (std::fabs(determinant) < 1e-12F) {
            continue; // parallel (two-sided: either winding counts)
        }
        const float inverse = 1.0F / determinant;
        const Vec3 s = origin - p0;
        const float u = dot(s, p) * inverse;
        if (u < 0.0F || u > 1.0F) {
            continue;
        }
        const Vec3 q = cross(s, e1);
        const float v = dot(direction, q) * inverse;
        if (v < 0.0F || u + v > 1.0F) {
            continue;
        }
        const float distance = dot(e2, q) * inverse;
        if (distance > 0.0F && distance < best) {
            best = distance;
        }
    }
    return best < std::numeric_limits<float>::max() ? std::optional<float>(best) : std::nullopt;
}

float wrapAngle(float angle) {
    while (angle > Pi) angle -= 2.0F * Pi;
    while (angle < -Pi) angle += 2.0F * Pi;
    return angle;
}

float screenAngle(const GizmoFrame& frame, const GizmoView& view, float x, float y) {
    const std::optional<std::array<float, 2>> centre = screenPoint(view, frame.origin);
    if (!centre) {
        return 0.0F;
    }
    return std::atan2(y - (*centre)[1], x - (*centre)[0]);
}

Vec3 ringPoint(const GizmoFrame& frame, const Vec3& axis, float angle) {
    const Vec3 helper = std::fabs(axis.y) < 0.9F ? Vec3{0, 1, 0} : Vec3{1, 0, 0};
    const Vec3 u = normalized(cross(axis, helper));
    const Vec3 v = cross(axis, u);
    return frame.origin + (u * std::cos(angle) + v * std::sin(angle)) * frame.length;
}

} // namespace

ViewRay viewRay(const GizmoView& view, float x, float y) {
    const float ndcX = 2.0F * x / static_cast<float>(std::max(1, view.width)) - 1.0F;
    const float ndcY = 2.0F * y / static_cast<float>(std::max(1, view.height)) - 1.0F;
    // Reversed Z: 1 = near plane; 0.5 lies between near and far (or
    // infinity), on the same ray through the eye.
    const std::array<float, 4> p = multiply(inverted(view.viewProjection), ndcX, ndcY, 0.5F, 1.0F);
    const float w = std::fabs(p[3]) > 1e-12F ? p[3] : 1e-12F;
    const Vec3 point{p[0] / w, p[1] / w, p[2] / w};
    return {view.eye, normalized(point - view.eye)};
}

std::optional<std::array<float, 2>> screenPoint(const GizmoView& view, const Vec3& point) {
    float clipW = 0.0F;
    const Vec3 ndc = projectPoint(view.viewProjection, point, &clipW);
    if (!(clipW > 1e-4F)) {
        return std::nullopt;
    }
    return std::array<float, 2>{(ndc.x + 1.0F) * 0.5F * static_cast<float>(view.width),
                                (ndc.y + 1.0F) * 0.5F * static_cast<float>(view.height)};
}

GizmoFrame gizmoFrame(const Mat4& parentWorld, const std::vector<float>& values, const GizmoView& view, float pixels) {
    using namespace SceneValues;
    GizmoFrame frame;
    frame.parentWorld = parentWorld;
    const Mat4 world = parentWorld * transformFromValues(values);
    const Vec3 pivot{valueAt(values, PivotX, 0.0F), valueAt(values, PivotY, 0.0F), valueAt(values, PivotZ, 0.0F)};
    frame.origin = transformPoint(world, pivot);

    const Vec3 angles{valueAt(values, RotateX, 0.0F), valueAt(values, RotateY, 0.0F), valueAt(values, RotateZ, 0.0F)};
    const int order = std::clamp(static_cast<int>(std::lround(valueAt(values, RotationOrderChoice, 0.0F))), 0,
                                 RotationOrderCount - 1);
    const float angle[3] = {angles.x, angles.y, angles.z};
    for (int k = 0; k < 3; ++k) {
        const int axis = OrderAxes[order][k];
        // A channel turns about its axis after the rotations applied
        // later have turned it (gimbal): R_after * e_axis.
        Mat4 after;
        for (int later = k + 1; later < 3; ++later) {
            const int laterAxis = OrderAxes[order][later];
            after = axisRotation(laterAxis, angle[laterAxis]) * after;
        }
        frame.rotate[static_cast<std::size_t>(axis)] =
            normalized(transformVector(frame.parentWorld, transformVector(after, Unit[axis])));
    }
    for (int axis = 0; axis < 3; ++axis) {
        frame.translate[static_cast<std::size_t>(axis)] = normalized(transformVector(frame.parentWorld, Unit[axis]));
        frame.scale[static_cast<std::size_t>(axis)] = normalized(transformVector(world, Unit[axis]));
    }

    // Constant size on screen: the world distance `pixels` covers at the
    // origin's depth (view plane through the origin).
    frame.length = 1.0F;
    if (const std::optional<std::array<float, 2>> centre = screenPoint(view, frame.origin)) {
        const ViewRay through = viewRay(view, (*centre)[0], (*centre)[1]);
        const ViewRay aside = viewRay(view, (*centre)[0] + pixels, (*centre)[1]);
        if (const std::optional<Vec3> hit = hitPlane(aside, frame.origin, through.direction)) {
            frame.length = std::max(length(*hit - frame.origin), 1e-5F);
        }
    }
    return frame;
}

Vec3 gizmoRingPoint(const GizmoFrame& frame, int axis, float angle) {
    return ringPoint(frame, frame.rotate[static_cast<std::size_t>(std::clamp(axis, 0, 2))], angle);
}

GizmoHandle pickHandle(const GizmoFrame& frame, GizmoMode mode, const GizmoView& view, float x, float y) {
    const std::optional<std::array<float, 2>> centre = screenPoint(view, frame.origin);
    if (!centre) {
        return GizmoHandle::None;
    }
    if (mode != GizmoMode::Rotate) {
        const float dx = x - (*centre)[0];
        const float dy = y - (*centre)[1];
        if (std::sqrt(dx * dx + dy * dy) <= CentrePickPixels) {
            return GizmoHandle::Centre;
        }
    }
    GizmoHandle best = GizmoHandle::None;
    float bestDistance = mode == GizmoMode::Rotate ? HandlePickPixels * 0.875F : HandlePickPixels;
    for (int axis = 0; axis < 3; ++axis) {
        float distance = std::numeric_limits<float>::max();
        if (mode == GizmoMode::Rotate) {
            const Vec3& normal = frame.rotate[static_cast<std::size_t>(axis)];
            std::optional<std::array<float, 2>> previous;
            for (int s = 0; s <= RingSegments; ++s) {
                const float angle = 2.0F * Pi * static_cast<float>(s) / RingSegments;
                const std::optional<std::array<float, 2>> point = screenPoint(view, ringPoint(frame, normal, angle));
                if (point && previous) {
                    distance = std::min(distance, distanceToSegment(x, y, *previous, *point));
                }
                previous = point;
            }
        } else {
            const Vec3& direction =
                (mode == GizmoMode::Translate ? frame.translate : frame.scale)[static_cast<std::size_t>(axis)];
            if (const std::optional<std::array<float, 2>> tip = screenPoint(view, frame.origin + direction * frame.length)) {
                distance = distanceToSegment(x, y, *centre, *tip);
            }
        }
        if (distance < bestDistance) {
            bestDistance = distance;
            best = static_cast<GizmoHandle>(axis);
        }
    }
    return best;
}

std::optional<float> surfaceAlong(const Scene3D& scene, const std::vector<Mat4>& world, const ViewRay& ray) {
    std::optional<float> best;
    const auto consider = [&best](const std::optional<float>& hit) { best = hit && (!best || *hit < *best) ? hit : best; };
    for (std::size_t i = 0; i < scene.nodeCount() && i < world.size(); ++i) {
        const auto payload = static_cast<std::size_t>(std::max(scene.payload[i], 0));
        Mat4 inside;
        if ((scene.kind[i] != SceneNodeKind::Mesh && scene.kind[i] != SceneNodeKind::Card) || !invert(world[i], &inside)) {
            continue;
        }
        const Vec3 origin = transformPoint(inside, ray.origin);
        const Vec3 way = transformVector(inside, ray.direction);
        if (scene.kind[i] == SceneNodeKind::Card) {
            const float t = std::fabs(way.z) > 1e-12F ? -origin.z / way.z : -1.0F;
            const Vec3 at = origin + way * t;
            if (t > 0.0F && std::fabs(at.x) <= 0.5F * scene.cards[payload].aspect && std::fabs(at.y) <= 0.5F) {
                consider(t);
            }
            continue;
        }
        const MeshData* mesh = scene.meshes[payload].get();
        if (!mesh || mesh->indices.empty()) {
            continue;
        }
        float from = 0.0F; // within its bounds
        float until = std::numeric_limits<float>::max();
        const float low[3] = {mesh->boundsMin.x, mesh->boundsMin.y, mesh->boundsMin.z};
        const float high[3] = {mesh->boundsMax.x, mesh->boundsMax.y, mesh->boundsMax.z};
        const float o[3] = {origin.x, origin.y, origin.z};
        const float d[3] = {way.x, way.y, way.z};
        for (int axis = 0; axis < 3; ++axis) {
            if (std::fabs(d[axis]) < 1e-12F) {
                until = o[axis] < low[axis] - 1e-5F || o[axis] > high[axis] + 1e-5F ? -1.0F : until;
                continue;
            }
            const float a = (low[axis] - 1e-5F - o[axis]) / d[axis];
            const float b = (high[axis] + 1e-5F - o[axis]) / d[axis];
            from = std::max(from, std::min(a, b));
            until = std::min(until, std::max(a, b));
        }
        if (from <= until && (!best || from < *best)) {
            consider(rayHitsMesh(*mesh, world[i], ray));
        }
    }
    return best;
}

std::int32_t pickNode(const Scene3D& scene, const std::vector<Mat4>& world, const GizmoView& view, float x,
                      float y) {
    std::int32_t best = -1;
    float bestDepth = std::numeric_limits<float>::max();
    const auto depthOf = [&](const Vec3& point) { return length(point - view.eye); };
    const auto consider = [&](std::size_t node, float depth) {
        if (depth < bestDepth) {
            bestDepth = depth;
            best = static_cast<std::int32_t>(node);
        }
    };
    for (std::size_t i = 0; i < scene.nodeCount() && i < world.size(); ++i) {
        const std::size_t payload = static_cast<std::size_t>(std::max(scene.payload[i], 0));
        const Mat4& m = world[i];
        switch (scene.kind[i]) {
        case SceneNodeKind::Mesh: {
            const MeshData* mesh = scene.meshes[payload].get();
            if (!mesh || mesh->indices.empty()) {
                break;
            }
            // The screen rectangle of the projected bounds (a cheap,
            // generous test: the overview picks objects, not triangles).
            float left = std::numeric_limits<float>::max();
            float top = left;
            float right = -left;
            float bottom = -left;
            bool behind = false;
            for (int corner = 0; corner < 8 && !behind; ++corner) {
                const Vec3 local{(corner & 1) ? mesh->boundsMax.x : mesh->boundsMin.x,
                                 (corner & 2) ? mesh->boundsMax.y : mesh->boundsMin.y,
                                 (corner & 4) ? mesh->boundsMax.z : mesh->boundsMin.z};
                const std::optional<std::array<float, 2>> p = screenPoint(view, transformPoint(m, local));
                if (!p) {
                    behind = true;
                    break;
                }
                left = std::min(left, (*p)[0]);
                right = std::max(right, (*p)[0]);
                top = std::min(top, (*p)[1]);
                bottom = std::max(bottom, (*p)[1]);
            }
            // Coarse: the screen rectangle; exact: the nearest triangle hit.
            if (!behind && x >= left && x <= right && y >= top && y <= bottom) {
                if (const std::optional<float> hit = rayHitsMesh(*mesh, m, viewRay(view, x, y))) {
                    consider(i, *hit);
                }
            }
            break;
        }
        case SceneNodeKind::Card: {
            const float half = 0.5F * scene.cards[payload].aspect;
            const Vec3 corners[4] = {{-half, 0.5F, 0.0F}, {half, 0.5F, 0.0F}, {half, -0.5F, 0.0F}, {-half, -0.5F, 0.0F}};
            std::array<std::array<float, 2>, 4> p{};
            bool visible = true;
            for (int k = 0; k < 4 && visible; ++k) {
                const std::optional<std::array<float, 2>> point = screenPoint(view, transformPoint(m, corners[k]));
                visible = point.has_value();
                if (point) {
                    p[static_cast<std::size_t>(k)] = *point;
                }
            }
            if (!visible) {
                break;
            }
            // Inside the convex quad: the same side of all four edges.
            int positive = 0;
            int negative = 0;
            for (std::size_t k = 0; k < 4; ++k) {
                const auto& a = p[k];
                const auto& b = p[(k + 1) % 4];
                const float side = (b[0] - a[0]) * (y - a[1]) - (b[1] - a[1]) * (x - a[0]);
                positive += side >= 0.0F ? 1 : 0;
                negative += side <= 0.0F ? 1 : 0;
            }
            if (positive == 4 || negative == 4) {
                consider(i, depthOf(transformPoint(m, {})));
            }
            break;
        }
        case SceneNodeKind::Camera:
        case SceneNodeKind::Light: {
            const Vec3 position = transformPoint(m, {});
            if (const std::optional<std::array<float, 2>> p = screenPoint(view, position)) {
                const float dx = x - (*p)[0];
                const float dy = y - (*p)[1];
                if (std::sqrt(dx * dx + dy * dy) <= PointPickPixels) {
                    // Small targets win over the meshes around them.
                    consider(i, 0.5F * depthOf(position));
                }
            }
            break;
        }
        case SceneNodeKind::Simulation: // has no transform to take hold of
        case SceneNodeKind::Group:
        case SceneNodeKind::Solid: break;
        }
    }
    return best;
}

std::int32_t placementOf(const Scene3D& scene, std::int32_t node, std::int32_t inside) {
    for (std::size_t p = static_cast<std::size_t>(inside + 1); p < scene.placements.size(); ++p) {
        if (scene.placements[p].holds(node)) {
            return static_cast<std::int32_t>(p);
        }
    }
    return -1;
}

GizmoDrag beginDrag(const GizmoFrame& frame, GizmoMode mode, GizmoHandle handle, std::vector<float> values,
                    float x, float y, const GizmoView& view) {
    GizmoDrag drag;
    drag.mode = mode;
    drag.handle = handle;
    drag.frame = frame;
    drag.values = std::move(values);
    drag.startX = x;
    drag.startY = y;
    drag.lastAngle = screenAngle(frame, view, x, y);
    return drag;
}

std::vector<std::pair<int, float>> dragEdits(GizmoDrag& drag, const GizmoView& view, float x, float y) {
    using namespace SceneValues;
    std::vector<std::pair<int, float>> edits;
    if (drag.handle == GizmoHandle::None) {
        return edits;
    }
    const GizmoFrame& frame = drag.frame;
    const int axis = static_cast<int>(drag.handle);
    const auto start = [&](int index, float fallback) { return valueAt(drag.values, index, fallback); };
    switch (drag.mode) {
    case GizmoMode::Translate: {
        const ViewRay before = viewRay(view, drag.startX, drag.startY);
        const ViewRay now = viewRay(view, x, y);
        if (drag.handle == GizmoHandle::Centre) {
            // In the view plane through the origin, back into parent space.
            const Vec3 normal = normalized(frame.origin - view.eye);
            const std::optional<Vec3> a = hitPlane(before, frame.origin, normal);
            const std::optional<Vec3> b = hitPlane(now, frame.origin, normal);
            if (!a || !b) {
                break;
            }
            const Vec3 delta = transformVector(inverted(frame.parentWorld), *b - *a);
            edits = {{TranslateX, start(TranslateX, 0.0F) + delta.x},
                     {TranslateY, start(TranslateY, 0.0F) + delta.y},
                     {TranslateZ, start(TranslateZ, 0.0F) + delta.z}};
            break;
        }
        const Vec3& direction = frame.translate[static_cast<std::size_t>(axis)];
        const std::optional<float> a = closestOnLine(frame.origin, direction, before);
        const std::optional<float> b = closestOnLine(frame.origin, direction, now);
        if (!a || !b) {
            break;
        }
        // One parent unit along the axis covers |parentWorld * e| world units.
        const float unit = std::max(length(transformVector(frame.parentWorld, Unit[axis])), 1e-9F);
        const int index = TranslateX + axis;
        edits = {{index, start(index, 0.0F) + (*b - *a) / unit}};
        break;
    }
    case GizmoMode::Rotate: {
        if (drag.handle == GizmoHandle::Centre) {
            break;
        }
        const float angle = screenAngle(frame, view, x, y);
        drag.turned += wrapAngle(angle - drag.lastAngle);
        drag.lastAngle = angle;
        // A right-handed turn about an axis that points at the viewer is
        // counter-clockwise on screen, i.e. a falling angle (y is down).
        const Vec3& rotationAxis = frame.rotate[static_cast<std::size_t>(axis)];
        float sign = dot(rotationAxis, view.eye - frame.origin) > 0.0F ? -1.0F : 1.0F;
        if (determinant3(frame.parentWorld) < 0.0F) {
            sign = -sign; // a mirrored parent space turns the other way
        }
        const int index = RotateX + axis;
        edits = {{index, start(index, 0.0F) + sign * drag.turned * 180.0F / Pi}};
        break;
    }
    case GizmoMode::Scale: {
        const std::optional<std::array<float, 2>> centre = screenPoint(view, frame.origin);
        if (!centre) {
            break;
        }
        if (drag.handle == GizmoHandle::Centre) {
            const float ratio = std::max(0.01F, 1.0F + ((x - drag.startX) - (y - drag.startY)) / 150.0F);
            edits = {{UniformScale, start(UniformScale, 1.0F) * ratio}};
            break;
        }
        const std::optional<std::array<float, 2>> tip =
            screenPoint(view, frame.origin + frame.scale[static_cast<std::size_t>(axis)] * frame.length);
        if (!tip) {
            break;
        }
        const float dx = (*tip)[0] - (*centre)[0];
        const float dy = (*tip)[1] - (*centre)[1];
        const float pixels = std::sqrt(dx * dx + dy * dy);
        if (pixels < 1.0F) {
            break; // the axis points at the viewer
        }
        // Mouse travel along the handle, in handle lengths.
        const float along = ((x - drag.startX) * dx + (y - drag.startY) * dy) / (pixels * pixels);
        const float ratio = std::max(0.01F, 1.0F + along);
        const int index = ScaleX + axis;
        edits = {{index, start(index, 1.0F) * ratio}};
        break;
    }
    }
    return edits;
}
