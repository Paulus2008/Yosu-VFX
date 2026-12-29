#include "DeformableSkin.h"

#include "backend/Concurrency/Parallel.h"
#include "backend/Scene3D/Model/Hash64.h"

#include <algorithm>
#include <cmath>

namespace {

struct State {
    const float* places;
    const float* speeds;
    const float* turns;
    const float* spins;
    State(const DeformableModel& model, const float* floats)
        : places(floats), speeds(floats + model.points.size() * 4), turns(floats + model.points.size() * 8), spins(floats + model.points.size() * 8 + model.rods.size() * 4) {}
    static Vec3 of(const float* rows, std::int32_t row) {
        const float* v = rows + static_cast<std::size_t>(row) * 4;
        return {v[0], v[1], v[2]};
    }
    Vec3 place(std::int32_t point) const { return of(places, point); }
    Vec3 speed(std::int32_t point) const { return of(speeds, point); }
};

struct Making {
    std::shared_ptr<MeshData> mesh = std::make_shared<MeshData>();
    std::shared_ptr<MeshData> next = std::make_shared<MeshData>();
    std::vector<float> velocities;
    explicit Making(std::size_t vertices) : velocities(vertices * 3) {
        mesh->positions.resize(vertices * 3);
        mesh->normals.resize(vertices * 3);
        next->positions.resize(vertices * 3);
    }
    void put(std::size_t vertex, const Vec3& p, const Vec3& n, const Vec3& v, float seconds) {
        const float place[3] = {p.x, p.y, p.z};
        const float normal[3] = {n.x, n.y, n.z};
        const float speed[3] = {v.x, v.y, v.z};
        for (std::size_t k = 0; k < 3; ++k) {
            mesh->positions[vertex * 3 + k] = place[k];
            mesh->normals[vertex * 3 + k] = normal[k];
            velocities[vertex * 3 + k] = speed[k];
            next->positions[vertex * 3 + k] = place[k] + speed[k] * seconds;
        }
    }
    DeformedMesh done(std::uint64_t content, const std::vector<std::int32_t>& materials) {
        Vec3 low{1e30F, 1e30F, 1e30F};
        Vec3 high = low * -1.0F;
        for (std::size_t i = 0; i < mesh->positions.size(); i += 3) {
            const float* p = mesh->positions.data() + i;
            low = {std::min(low.x, p[0]), std::min(low.y, p[1]), std::min(low.z, p[2])};
            high = {std::max(high.x, p[0]), std::max(high.y, p[1]), std::max(high.z, p[2])};
        }
        mesh->boundsMin = low;
        mesh->boundsMax = high;
        mesh->contentHash = content;
        next->normals = mesh->normals;
        next->indices = mesh->indices;
        next->boundsMin = low;
        next->boundsMax = high;
        next->contentHash = content ^ 0x9E3779B97F4A7C15ULL;
        DeformedMesh out;
        out.mesh = std::move(mesh);
        out.next = std::move(next);
        out.velocities = std::move(velocities);
        out.materials = materials;
        return out;
    }
};

DeformedMesh bent(const DeformableModel& model, const DeformableModel::Object& object, const State& state, float seconds, std::uint64_t content) {
    const DeformableModel::Skin& skin = object.skin;
    if (!skin.mesh || skin.corners.empty()) {
        return {};
    }
    const bool solid = object.kind == DeformableKind::Solid;
    std::vector<Vec3> normals(solid ? 0 : static_cast<std::size_t>(object.points)); // of the points of a cloth
    parallelFor(static_cast<int>(normals.size()), [&](int from, int to) {
        for (int i = from; i < to; ++i) {
            const std::int32_t row = object.firstPoint + i;
            const DeformableModel::Point& point = model.points[static_cast<std::size_t>(row)];
            const Vec3 here = state.place(row);
            Vec3 sum;
            for (std::int32_t f = point.links[1]; f < point.links[1] + point.links[2]; ++f) {
                sum = sum + cross(state.place(model.faces[static_cast<std::size_t>(f) * 2]) - here, state.place(model.faces[static_cast<std::size_t>(f) * 2 + 1]) - here);
            }
            normals[static_cast<std::size_t>(i)] = normalized(sum);
        }
    }, 2048);
    Making out(skin.corners.size());
    out.mesh->uvs = skin.mesh->uvs;
    out.mesh->indices = skin.mesh->indices;
    out.mesh->subMeshes = skin.mesh->subMeshes;
    parallelFor(static_cast<int>(skin.corners.size()), [&](int from, int to) {
        for (int i = from; i < to; ++i) {
            const auto vertex = static_cast<std::size_t>(i);
            const DeformableModel::Skin::Corner& corner = skin.corners[vertex];
            if (!solid) {
                out.put(vertex, state.place(corner.at[0]), normals[static_cast<std::size_t>(corner.at[0] - object.firstPoint)], state.speed(corner.at[0]), seconds);
                continue;
            }
            Vec3 place;
            Vec3 speed;
            Vec3 at[4];
            for (std::size_t k = 0; k < 4; ++k) {
                at[k] = state.place(corner.at[k]);
                place = place + at[k] * corner.share[k];
                speed = speed + state.speed(corner.at[k]) * corner.share[k];
            }
            // Normals go with the sides of the space round them: cofactors of the change of shape.
            const std::array<float, 9>& back = skin.backs[vertex];
            Vec3 f[3];
            for (std::size_t c = 0; c < 3; ++c) f[c] = (at[1] - at[0]) * back[c * 3] + (at[2] - at[0]) * back[c * 3 + 1] + (at[3] - at[0]) * back[c * 3 + 2];
            const float* n = skin.mesh->normals.data() + vertex * 3;
            const Vec3 normal = cross(f[1], f[2]) * n[0] + cross(f[2], f[0]) * n[1] + cross(f[0], f[1]) * n[2];
            out.put(vertex, place, normalized(normal), speed, seconds);
        }
    }, 1024);
    return out.done(content, skin.materials);
}

constexpr int Sides = 12;

// A ring round every end of a rod, closed where the rope ends or is torn.
DeformedMesh piped(const DeformableModel::Object& object, const State& state, float seconds, std::uint64_t content) {
    const float radius = object.skin.radius;
    const auto torn = [&](std::int32_t rod) { return state.spins[static_cast<std::size_t>(object.firstRod + rod) * 4 + 3] < 0.0F; };
    const auto turned = [&](std::int32_t rod, const Vec3& v) {
        const float* q = state.turns + static_cast<std::size_t>(object.firstRod + rod) * 4;
        const Vec3 axis{q[0], q[1], q[2]};
        return v + cross(axis, cross(axis, v) + v * q[3]) * 2.0F;
    };
    const std::int32_t points = object.points;
    std::vector<std::pair<std::int32_t, std::int32_t>> pieces; // first and last point
    for (std::int32_t from = 0; from + 1 < points;) {
        std::int32_t to = from;
        while (to + 1 < points && !torn(to)) ++to;
        if (to > from) pieces.emplace_back(from, to);
        from = std::max(to, from) + 1;
    }
    std::size_t rings = 0;
    for (const auto& [from, to] : pieces) rings += static_cast<std::size_t>(to - from + 1);
    const std::size_t ring = Sides + 1; // the last one again: another uv
    Making out(rings * ring + pieces.size() * 2 * ring);
    out.mesh->uvs.resize(out.mesh->positions.size() / 3 * 2);
    std::size_t vertex = 0;
    for (const auto& [from, to] : pieces) {
        const auto first = static_cast<std::uint32_t>(vertex);
        for (std::int32_t i = from; i <= to; ++i) {
            const std::int32_t before = std::max(i - 1, from);
            const std::int32_t after = std::min(i, to - 1);
            const Vec3 along = normalized(turned(before, {0.0F, 0.0F, 1.0F}) + turned(after, {0.0F, 0.0F, 1.0F}));
            Vec3 side = turned(before, {1.0F, 0.0F, 0.0F}) + turned(after, {1.0F, 0.0F, 0.0F});
            side = normalized(side - along * dot(side, along));
            const Vec3 other = cross(along, side);
            for (std::size_t s = 0; s < ring; ++s, ++vertex) {
                const float angle = 6.28318530718F * static_cast<float>(s % Sides) / Sides;
                const Vec3 normal = side * std::cos(angle) + other * std::sin(angle);
                out.put(vertex, state.place(object.firstPoint + i) + normal * radius, normal, state.speed(object.firstPoint + i), seconds);
                out.mesh->uvs[vertex * 2] = static_cast<float>(s) / Sides;
                out.mesh->uvs[vertex * 2 + 1] = static_cast<float>(i);
            }
        }
        std::vector<std::uint32_t>& indices = out.mesh->indices;
        for (std::uint32_t r = 0; r < static_cast<std::uint32_t>(to - from); ++r) {
            for (std::uint32_t s = 0; s < Sides; ++s) {
                const std::uint32_t a = first + r * static_cast<std::uint32_t>(ring) + s;
                const std::uint32_t b = a + static_cast<std::uint32_t>(ring);
                indices.insert(indices.end(), {a, a + 1, b + 1, a, b + 1, b});
            }
        }
        for (const bool end : {false, true}) {
            const std::int32_t i = end ? to : from;
            const std::size_t rim = first + (end ? static_cast<std::size_t>(to - from) : 0) * ring;
            const Vec3 normal = turned(end ? to - 1 : from, {0.0F, 0.0F, end ? 1.0F : -1.0F});
            const auto cap = static_cast<std::uint32_t>(vertex);
            for (std::size_t s = 0; s < ring; ++s, ++vertex) {
                const float* p = out.mesh->positions.data() + (rim + s) * 3;
                out.put(vertex, {p[0], p[1], p[2]}, normal, state.speed(object.firstPoint + i), seconds);
            }
            for (std::uint32_t s = 1; s + 1 < Sides; ++s) {
                end ? indices.insert(indices.end(), {cap, cap + s, cap + s + 1}) : indices.insert(indices.end(), {cap, cap + s + 1, cap + s});
            }
        }
    }
    if (out.mesh->indices.empty()) {
        return {};
    }
    out.mesh->subMeshes = {{0, static_cast<std::uint32_t>(out.mesh->indices.size()), {}}};
    return out.done(content, object.skin.materials);
}

} // namespace

std::vector<DeformedMesh> skinned(const DeformableModel& model, const float* floats, double frameSeconds, std::uint64_t content) {
    const State state(model, floats);
    std::vector<DeformedMesh> out;
    for (const DeformableModel::Object& object : model.objects) {
        Hasher64 name(content);
        name.add(static_cast<std::uint64_t>(out.size()) + 1);
        const auto seconds = static_cast<float>(frameSeconds);
        out.push_back(object.points == 0                           ? DeformedMesh()
                      : object.kind == DeformableKind::Rope ? piped(object, state, seconds, name.value())
                                                                   : bent(model, object, state, seconds, name.value()));
    }
    return out;
}
