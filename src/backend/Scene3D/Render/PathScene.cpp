#include "PathScene.h"

#include "backend/Scene3D/Model/Hash64.h"

#include <algorithm>
#include <cmath>
#include <numeric>

PathEmitters pathEmittersOf(const SceneFrameData& frame, const std::vector<const MeshData*>& meshes) {
    PathEmitters result;
    result.byDraw.assign(frame.draws.size(), -1);
    struct Bright {
        std::size_t draw;
        float luminance;
    };
    std::vector<Bright> candidates;
    for (std::size_t i = 0; i < frame.draws.size(); ++i) {
        const DrawRecord& draw = frame.draws[i];
        const SceneDraw& surface = frame.surfaces[i];
        const std::uint32_t indices = surface.indices > 0 ? surface.indices : static_cast<std::uint32_t>(meshes[i]->indices.size());
        const bool unlit = draw.flags[0] == static_cast<std::int32_t>(SurfaceShading::Unlit);
        // What a picture shows is not known here: as if it were grey.
        const float base = unlit ? (surface.pictures[0] >= 0 ? 0.18F : 1.0F) : 0.0F;
        const float glow = surface.pictures[static_cast<std::size_t>(TextureSlot::Emission)] >= 0 ? 0.18F : 1.0F;
        const auto channel = [&](std::size_t c) { return draw.emission[c] * glow + draw.baseColor[c] * base; };
        const float luminance = 0.2126F * channel(0) + 0.7152F * channel(1) + 0.0722F * channel(2);
        if (!surface.catcher && luminance > 0.0F && indices >= 3 && indices / 3 <= PathEmitters::MostTriangles) {
            candidates.push_back({i, luminance});
        }
    }
    for (const Bright& bright : candidates) {
        const SceneDraw& surface = frame.surfaces[bright.draw];
        const MeshData& mesh = *meshes[bright.draw];
        Mat4 model;
        std::copy(std::begin(frame.draws[bright.draw].model), std::end(frame.draws[bright.draw].model), model.m.begin());
        const std::uint32_t indices = surface.indices > 0 ? surface.indices : static_cast<std::uint32_t>(mesh.indices.size());
        const auto corner = [&](std::uint32_t index) {
            const std::size_t v = static_cast<std::size_t>(mesh.indices[surface.firstIndex + index]) * 3;
            return transformPoint(model, {mesh.positions[v], mesh.positions[v + 1], mesh.positions[v + 2]});
        };
        PathEmitter row{};
        row.draw = static_cast<std::uint32_t>(bright.draw);
        row.first = static_cast<std::uint32_t>(result.shares.size());
        row.count = indices / 3;
        double area = 0.0;
        Vec3 low{1e30F, 1e30F, 1e30F};
        Vec3 high{-1e30F, -1e30F, -1e30F};
        for (std::uint32_t t = 0; t < row.count; ++t) {
            const std::array<Vec3, 3> p{corner(t * 3), corner(t * 3 + 1), corner(t * 3 + 2)};
            area += 0.5 * static_cast<double>(length(cross(p[1] - p[0], p[2] - p[0])));
            result.shares.push_back(static_cast<float>(area));
            for (const Vec3& v : p) {
                low = {std::min(low.x, v.x), std::min(low.y, v.y), std::min(low.z, v.z)};
                high = {std::max(high.x, v.x), std::max(high.y, v.y), std::max(high.z, v.z)};
            }
        }
        if (!(area > 0.0) || !std::isfinite(area)) {
            result.shares.resize(row.first);
            continue;
        }
        std::for_each(result.shares.begin() + row.first, result.shares.end(), [area](float& share) { share = static_cast<float>(share / area); });
        result.shares.back() = 1.0F;
        const Vec3 centre = (low + high) * 0.5F;
        row.ball[0] = centre.x;
        row.ball[1] = centre.y;
        row.ball[2] = centre.z;
        row.ball[3] = 0.5F * length(high - low);
        row.area = static_cast<float>(area);
        row.power = row.area * bright.luminance;
        result.rows.push_back(row);
    }
    if (result.rows.size() > PathEmitters::Most) {
        std::nth_element(result.rows.begin(), result.rows.begin() + PathEmitters::Most, result.rows.end(),
                         [](const PathEmitter& a, const PathEmitter& b) { return a.power > b.power; });
        result.rows.resize(PathEmitters::Most);
    }
    for (std::size_t i = 0; i < result.rows.size(); ++i) {
        result.byDraw[result.rows[i].draw] = static_cast<std::int32_t>(i);
    }
    return result;
}

MeshHandle meshBetween(const MeshData& mesh, const MeshData& next, float later) {
    auto made = std::make_shared<MeshData>(mesh);
    for (std::size_t i = 0; i < std::min(made->positions.size(), next.positions.size()); ++i) {
        made->positions[i] += (next.positions[i] - made->positions[i]) * later;
    }
    Hasher64 hasher(mesh.contentHash);
    hasher.add(next.contentHash);
    hasher.add(later);
    made->contentHash = hasher.value();
    return made;
}
