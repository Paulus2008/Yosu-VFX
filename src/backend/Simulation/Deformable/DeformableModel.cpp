#include "DeformableModel.h"

#include "backend/Simulation/Fields/SimulationField.h"

#include "backend/Scene3D/Model/Hash64.h"
#include "backend/Simulation/SignedDistance.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <map>
#include <queue>
#include <tuple>
#include <unordered_map>

namespace {

using Model = DeformableModel;
using Edge = std::pair<std::int32_t, std::int32_t>; // of points, the lower first
Edge edgeOf(std::int32_t a, std::int32_t b) { return {std::min(a, b), std::max(a, b)}; }

// Points that are no further apart than this share of `detail` keep out of each other's way
// without a hole between them a third could slip through.
constexpr float Bubble = 0.36F;

Vec3 pointAt(const std::vector<float>& values, std::size_t i) { return {values[i * 3], values[i * 3 + 1], values[i * 3 + 2]}; }
Vec3 restOf(const Model::Point& p) { return {p.rest[0], p.rest[1], p.rest[2]}; }

// The angle between two triangles at their edge c-d; 0: flat.
float foldOf(const Vec3& a, const Vec3& b, const Vec3& c, const Vec3& d) {
    const Vec3 one = cross(a - c, a - d);
    const Vec3 two = cross(b - d, b - c);
    return std::atan2(dot(cross(one, two), normalized(d - c)), dot(one, two));
}

// Of three edges the columns of a matrix, inverted; false: they lie in a plane.
bool inverse3(const Vec3& a, const Vec3& b, const Vec3& c, std::array<float, 9>* out, double* determinant) {
    const auto wide = [](const Vec3& v) { return std::array<double, 3>{v.x, v.y, v.z}; };
    const std::array<double, 3> m[3] = {wide(a), wide(b), wide(c)};
    const auto crossed = [](const std::array<double, 3>& x, const std::array<double, 3>& y) {
        return std::array<double, 3>{x[1] * y[2] - x[2] * y[1], x[2] * y[0] - x[0] * y[2], x[0] * y[1] - x[1] * y[0]};
    };
    const std::array<double, 3> rows[3] = {crossed(m[1], m[2]), crossed(m[2], m[0]), crossed(m[0], m[1])};
    *determinant = m[0][0] * rows[0][0] + m[0][1] * rows[0][1] + m[0][2] * rows[0][2];
    if (std::abs(*determinant) < 1e-30) {
        return false;
    }
    for (std::size_t column = 0; column < 3; ++column) {
        for (std::size_t row = 0; row < 3; ++row) {
            (*out)[column * 3 + row] = static_cast<float>(rows[row][column] / *determinant);
        }
    }
    return true;
}

} // namespace

std::vector<float> DeformableModel::start() const {
    std::vector<float> state(stateFloats(), 0.0F);
    const std::size_t n = points.size();
    for (std::size_t i = 0; i < n; ++i) {
        std::copy_n(points[i].rest, 4, state.data() + i * 4);
        const float speed[3] = {speeds[i].x, speeds[i].y, speeds[i].z};
        std::copy_n(speed, 3, state.data() + (n + i) * 4);
    }
    for (std::size_t i = 0; i < rods.size(); ++i) {
        std::copy_n(rods[i].turn, 4, state.data() + (2 * n + i) * 4);
    }
    return state;
}

DeformableBuilder::Material::Material(const std::vector<float>& values) {
    using namespace DeformableValues;
    const auto at = [&](int index) { return static_cast<std::size_t>(index) < values.size() ? values[static_cast<std::size_t>(index)] : 0.0F; };
    kind = static_cast<DeformableKind>(std::clamp(static_cast<int>(std::lround(at(Kind))), 0, 2));
    const bool rope = kind == DeformableKind::Rope;
    detail = std::max(at(Detail), 1e-3F);
    weight = std::max(at(rope ? Line : kind == DeformableKind::Cloth ? Sheet : Density), 1e-5F);
    thickness = std::max(rope ? at(Radius) : at(Thickness), 1e-5F);
    stretch = std::max(at(rope ? Pull : Stretch), 1e-3F);
    bend = std::max(at(rope ? RopeBend : Bend), 0.0F);
    twist = std::max(at(RopeTwist), 0.0F);
    tear = std::max(at(Tear), 0.0F);
    young = std::max(at(Young), 1.0F);
    poisson = std::clamp(at(Poisson), 0.0F, 0.495F);
    damping = std::max(at(Damping), 0.0F);
    friction = std::max(at(Friction), 0.0F);
    drag = std::max(at(Drag), 0.0F);
    velocity = {at(Velocity), at(Velocity + 1), at(Velocity + 2)};
}

// --- a finer mesh ------------------------------------------------------------------------

struct DeformableBuilder::Fine {
    std::vector<Vec3> points; // of the surface, each once
    struct Vertex {
        std::int32_t point = 0;
        Vec3 normal;
        float u = 0.0F;
        float v = 0.0F;
    };
    std::vector<Vertex> vertices; // of what is seen: more where uvs or normals part
    std::vector<std::array<std::int32_t, 3>> faces; // of vertices
    std::vector<std::int32_t> materials;            // by face
    float detail = 0.0F;

    std::array<std::int32_t, 3> pointsOf(std::size_t face) const {
        const auto& f = faces[face];
        return {vertices[static_cast<std::size_t>(f[0])].point, vertices[static_cast<std::size_t>(f[1])].point, vertices[static_cast<std::size_t>(f[2])].point};
    }
    // The mesh with a part for each material, and those.
    MeshHandle mesh(std::vector<std::int32_t>* parts) const {
        auto out = std::make_shared<MeshData>();
        for (const Vertex& vertex : vertices) {
            const Vec3& p = points[static_cast<std::size_t>(vertex.point)];
            out->positions.insert(out->positions.end(), {p.x, p.y, p.z});
            out->normals.insert(out->normals.end(), {vertex.normal.x, vertex.normal.y, vertex.normal.z});
            out->uvs.insert(out->uvs.end(), {vertex.u, vertex.v});
        }
        std::vector<std::size_t> order(faces.size());
        for (std::size_t i = 0; i < order.size(); ++i) order[i] = i;
        std::stable_sort(order.begin(), order.end(), [this](std::size_t a, std::size_t b) { return materials[a] < materials[b]; });
        for (const std::size_t face : order) {
            if (parts->empty() || parts->back() != materials[face]) {
                parts->push_back(materials[face]);
                out->subMeshes.push_back({static_cast<std::uint32_t>(out->indices.size()), 0, {}});
            }
            out->subMeshes.back().indexCount += 3;
            for (const std::int32_t vertex : faces[face]) out->indices.push_back(static_cast<std::uint32_t>(vertex));
        }
        out->finalize();
        return out;
    }
};

// The longest edges are halved until none is much longer than `detail`: with all triangles at
// it at once, so there are no gaps, and the longest first, so none gets thin.
DeformableBuilder::Fine DeformableBuilder::refined(const RigidSolid& whole, float detail) {
    Fine fine;
    const MeshData& mesh = *whole.mesh;
    const float size = length(whole.pieces[0].high - whole.pieces[0].low);
    const float weld = std::max(size * 1e-5F, 1e-7F);
    std::map<std::tuple<std::int64_t, std::int64_t, std::int64_t>, std::int32_t> places;
    for (std::size_t i = 0; i < mesh.vertexCount(); ++i) {
        const Vec3 p = pointAt(mesh.positions, i);
        const auto cell = [weld](float x) { return static_cast<std::int64_t>(std::llround(static_cast<double>(x) / weld)); };
        const auto [known, isNew] = places.try_emplace({cell(p.x), cell(p.y), cell(p.z)}, static_cast<std::int32_t>(fine.points.size()));
        if (isNew) fine.points.push_back(p);
        fine.vertices.push_back({known->second, pointAt(mesh.normals, i), mesh.uvs[i * 2], mesh.uvs[i * 2 + 1]});
    }
    double area = 0.0;
    for (const RigidSolid::Range& range : whole.ranges) {
        for (std::uint32_t i = range.first; i + 2 < range.first + range.count; i += 3) {
            const std::array<std::int32_t, 3> face{static_cast<std::int32_t>(mesh.indices[i]), static_cast<std::int32_t>(mesh.indices[i + 1]), static_cast<std::int32_t>(mesh.indices[i + 2])};
            fine.faces.push_back(face);
            fine.materials.push_back(range.part);
            const std::array<std::int32_t, 3> p = fine.pointsOf(fine.faces.size() - 1);
            const Vec3 a = fine.points[static_cast<std::size_t>(p[0])];
            const float own = 0.5F * length(cross(fine.points[static_cast<std::size_t>(p[1])] - a, fine.points[static_cast<std::size_t>(p[2])] - a));
            if (p[0] == p[1] || p[1] == p[2] || p[2] == p[0] || !(own > 0.0F)) {
                fine.faces.pop_back();
                fine.materials.pop_back();
                continue;
            }
            area += static_cast<double>(own);
        }
    }
    detail = std::max(detail, static_cast<float>(std::sqrt(2.0 * area / MostPoints)));
    fine.detail = detail;

    std::map<Edge, std::vector<std::int32_t>> around; // faces at an edge
    using Longest = std::tuple<float, std::int32_t, std::int32_t>;
    std::priority_queue<Longest> waiting;
    const auto note = [&](std::int32_t a, std::int32_t b, std::int32_t face) {
        std::vector<std::int32_t>& faces = around[edgeOf(a, b)];
        if (faces.empty()) {
            const float long_ = length(fine.points[static_cast<std::size_t>(a)] - fine.points[static_cast<std::size_t>(b)]);
            if (long_ > 1.2F * detail) waiting.emplace(long_, std::min(a, b), std::max(a, b));
        }
        faces.push_back(face);
    };
    for (std::size_t f = 0; f < fine.faces.size(); ++f) {
        const auto p = fine.pointsOf(f);
        for (std::size_t k = 0; k < 3; ++k) note(p[k], p[(k + 1) % 3], static_cast<std::int32_t>(f));
    }
    while (!waiting.empty()) {
        const auto [unused, a, b] = waiting.top();
        waiting.pop();
        const auto found = around.find({a, b});
        if (found == around.end() || found->second.empty()) {
            continue;
        }
        const std::vector<std::int32_t> split = std::move(found->second);
        around.erase(found);
        const auto middle = static_cast<std::int32_t>(fine.points.size());
        fine.points.push_back((fine.points[static_cast<std::size_t>(a)] + fine.points[static_cast<std::size_t>(b)]) * 0.5F);
        std::map<Edge, std::int32_t> made; // vertices, by those at the ends
        for (const std::int32_t f : split) {
            const auto face = static_cast<std::size_t>(f);
            const auto p = fine.pointsOf(face);
            std::size_t k = 0;
            while (edgeOf(p[k], p[(k + 1) % 3]) != Edge{a, b}) ++k;
            const std::int32_t from = fine.faces[face][k];
            const std::int32_t to = fine.faces[face][(k + 1) % 3];
            const std::int32_t far = fine.faces[face][(k + 2) % 3];
            const auto [vertex, isNew] = made.try_emplace(edgeOf(from, to), static_cast<std::int32_t>(fine.vertices.size()));
            if (isNew) {
                const Fine::Vertex& one = fine.vertices[static_cast<std::size_t>(from)];
                const Fine::Vertex& two = fine.vertices[static_cast<std::size_t>(to)];
                fine.vertices.push_back({middle, normalized(one.normal + two.normal), 0.5F * (one.u + two.u), 0.5F * (one.v + two.v)});
            }
            const auto other = static_cast<std::int32_t>(fine.faces.size());
            fine.faces[face] = {from, vertex->second, far};
            fine.faces.push_back({vertex->second, to, far});
            fine.materials.push_back(fine.materials[face]);
            std::vector<std::int32_t>& moved = around[edgeOf(p[(k + 1) % 3], p[(k + 2) % 3])];
            std::replace(moved.begin(), moved.end(), f, other);
            note(p[k], middle, f);
            note(middle, p[(k + 1) % 3], other);
            note(middle, p[(k + 2) % 3], f);
            around[edgeOf(middle, p[(k + 2) % 3])].push_back(other);
        }
    }
    return fine;
}

// --- objects -----------------------------------------------------------------------------

void DeformableBuilder::add(DeformableModel::Kind kind, std::array<std::int32_t, 4> at, std::initializer_list<float> values) {
    Model::Constraint constraint{};
    std::copy(at.begin(), at.end(), constraint.at);
    std::copy(values.begin(), values.end(), constraint.values);
    unsorted_[static_cast<std::size_t>(kind)].push_back(constraint);
}

// What lies round each point: Point::links.
void DeformableBuilder::surround(const std::vector<std::array<std::int32_t, 3>>& triangles, const DeformableModel::Object& object) {
    std::vector<std::int32_t> counts(static_cast<std::size_t>(object.points), 0);
    for (const auto& t : triangles) {
        for (const std::int32_t p : t) ++counts[static_cast<std::size_t>(p - object.firstPoint)];
    }
    auto first = static_cast<std::int32_t>(model_->faces.size() / 2);
    for (std::int32_t i = 0; i < object.points; ++i) {
        Model::Point& point = model_->points[static_cast<std::size_t>(object.firstPoint + i)];
        point.links[1] = first;
        point.links[2] = 0;
        first += counts[static_cast<std::size_t>(i)];
    }
    model_->faces.resize(static_cast<std::size_t>(first) * 2);
    for (const auto& t : triangles) {
        for (std::size_t k = 0; k < 3; ++k) {
            Model::Point& point = model_->points[static_cast<std::size_t>(t[k])];
            const auto at = static_cast<std::size_t>(point.links[1] + point.links[2]++) * 2;
            model_->faces[at] = t[(k + 1) % 3];
            model_->faces[at + 1] = t[(k + 2) % 3];
        }
    }
}

void DeformableBuilder::add(const Material& material, const std::vector<RigidPart>& parts, const std::vector<Hold>& holds, const RigidLayout* bodies) {
    Model::Object object;
    object.kind = material.kind;
    object.firstPoint = static_cast<std::int32_t>(model_->points.size());
    object.firstRod = static_cast<std::int32_t>(model_->rods.size());
    if (const RigidSolidHandle whole = solidOf(parts); whole && !whole->pieces.empty()) {
        const Fine fine = refined(*whole, material.detail);
        if (!fine.faces.empty()) {
            material.kind == DeformableKind::Cloth ? addCloth(material, fine, &object) : addSolid(material, *whole, fine, &object);
        }
    }
    object.points = static_cast<std::int32_t>(model_->points.size()) - object.firstPoint;
    model_->objects.push_back(object);
    hold(holds, bodies, object);
    if (material.kind == DeformableKind::Cloth) tether(material, object);
}

void DeformableBuilder::addCloth(const Material& material, const Fine& fine, DeformableModel::Object* object) {
    const std::int32_t base = object->firstPoint;
    const auto number = static_cast<std::int32_t>(model_->objects.size());
    std::vector<double> areas(fine.points.size(), 0.0);
    struct Seam {
        std::int32_t far[2] = {-1, -1};
        int faces = 0;
        double area = 0.0;
    };
    std::map<Edge, Seam> seams;
    std::vector<std::array<std::int32_t, 3>> triangles;
    for (std::size_t f = 0; f < fine.faces.size(); ++f) {
        const auto p = fine.pointsOf(f);
        const auto at = [&](std::size_t k) { return fine.points[static_cast<std::size_t>(p[k])]; };
        const double area = 0.5 * static_cast<double>(length(cross(at(1) - at(0), at(2) - at(0))));
        triangles.push_back({base + p[0], base + p[1], base + p[2]});
        for (std::size_t k = 0; k < 3; ++k) {
            areas[static_cast<std::size_t>(p[k])] += area / 3.0;
            Seam& seam = seams[edgeOf(p[k], p[(k + 1) % 3])];
            if (seam.faces < 2) seam.far[seam.faces] = p[(k + 2) % 3];
            ++seam.faces;
            seam.area += area;
        }
    }
    std::vector<std::pair<float, int>> edges(fine.points.size(), {0.0F, 0}); // sum, count
    for (const auto& [edge, seam] : seams) {
        const Vec3 c = fine.points[static_cast<std::size_t>(edge.first)];
        const Vec3 d = fine.points[static_cast<std::size_t>(edge.second)];
        const float along = length(d - c);
        for (const std::int32_t end : {edge.first, edge.second}) {
            edges[static_cast<std::size_t>(end)].first += along;
            ++edges[static_cast<std::size_t>(end)].second;
        }
        // Springs of all directions pull along one with a third of what they have; folds likewise, by 3 / 8.
        add(Model::Kind::Stretch, {base + edge.first, base + edge.second, -1, -1}, {along, along * along / (material.stretch * static_cast<float>(seam.area))});
        if (seam.faces == 2 && material.bend > 0.0F) { // Grinspun et al. 2003
            const Vec3 a = fine.points[static_cast<std::size_t>(seam.far[0])];
            const Vec3 b = fine.points[static_cast<std::size_t>(seam.far[1])];
            add(Model::Kind::Bend, {base + seam.far[0], base + seam.far[1], base + edge.first, base + edge.second},
                {foldOf(a, b, c, d), static_cast<float>(seam.area) / (8.0F * along * along * material.bend)});
        }
    }
    for (std::size_t i = 0; i < fine.points.size(); ++i) {
        const Vec3 p = fine.points[i];
        Model::Point point{};
        const auto mass = static_cast<float>(std::max(areas[i] * static_cast<double>(material.weight), 1e-9));
        const float mean = edges[i].second > 0 ? edges[i].first / static_cast<float>(edges[i].second) : fine.detail;
        const float rest[4] = {p.x, p.y, p.z, 1.0F / mass};
        const float body[4] = {material.thickness, std::max(0.5F * material.thickness, Bubble * mean), 0.0F, material.drag};
        std::copy(std::begin(rest), std::end(rest), point.rest);
        std::copy(std::begin(body), std::end(body), point.body);
        point.links[0] = -1;
        point.links[3] = number;
        point.anchor = -1;
        point.friction = material.friction;
        point.damping = material.damping;
        model_->points.push_back(point);
        model_->speeds.push_back(material.velocity);
        model_->mass += mass;
    }
    object->points = static_cast<std::int32_t>(fine.points.size());
    surround(triangles, *object);
    object->skin.mesh = fine.mesh(&object->skin.materials);
    for (const Fine::Vertex& vertex : fine.vertices) {
        object->skin.corners.push_back({{base + vertex.point, 0, 0, 0}, {1.0F, 0.0F, 0.0F, 0.0F}});
    }
}

// Cubes of five tetrahedra each fill it; their outer corners are drawn onto its surface.
void DeformableBuilder::addSolid(const Material& material, const RigidSolid& whole, const Fine& fine, DeformableModel::Object* object) {
    std::vector<SimulationTriangle> triangles;
    for (std::size_t f = 0; f < fine.faces.size(); ++f) {
        const auto p = fine.pointsOf(f);
        triangles.push_back({fine.points[static_cast<std::size_t>(p[0])], fine.points[static_cast<std::size_t>(p[1])], fine.points[static_cast<std::size_t>(p[2])]});
    }
    const RigidSolid::Piece& piece = whole.pieces[0];
    const Vec3 size = piece.high - piece.low;
    const float longest = std::max({size.x, size.y, size.z});
    const double volume = std::max(static_cast<double>(piece.volume), 1e-12);
    float cell = std::clamp(std::max(material.detail, static_cast<float>(std::cbrt(5.0 * volume / MostSolids))), 1e-4F, longest);
    const SignedDistance distance = SignedDistance::of(triangles, std::clamp(static_cast<int>(longest / cell * 3.0F), 24, 160));
    const auto slopeAt = [&](const Vec3& p) {
        const float h = 0.5F * distance.cell;
        return normalized({distance.at(p + Vec3{h, 0, 0}) - distance.at(p - Vec3{h, 0, 0}), distance.at(p + Vec3{0, h, 0}) - distance.at(p - Vec3{0, h, 0}),
                           distance.at(p + Vec3{0, 0, h}) - distance.at(p - Vec3{0, 0, h})});
    };
    struct Lattice {
        std::array<std::int32_t, 3> size{};
        Vec3 origin;
        std::vector<Vec3> nodes;
        std::vector<std::array<std::int32_t, 4>> solids;
        std::vector<std::int32_t> cells; // of each
    } lattice;
    for (int tries = 0; tries < 4 && lattice.solids.empty(); ++tries, cell *= tries > 0 ? 0.5F : 1.0F) {
        lattice = {};
        const float sides[3] = {size.x, size.y, size.z};
        for (std::size_t axis = 0; axis < 3; ++axis) lattice.size[axis] = std::max(static_cast<std::int32_t>(std::lround(sides[axis] / cell)), 1) + 2;
        const float steps[3] = {sides[0] / static_cast<float>(lattice.size[0] - 2), sides[1] / static_cast<float>(lattice.size[1] - 2), sides[2] / static_cast<float>(lattice.size[2] - 2)};
        const Vec3 step{std::max(steps[0], 0.2F * cell), std::max(steps[1], 0.2F * cell), std::max(steps[2], 0.2F * cell)};
        lattice.origin = piece.low - step;
        const auto nodeAt = [&](int x, int y, int z) { return x + (lattice.size[0] + 1) * (y + (lattice.size[1] + 1) * z); };
        std::vector<Vec3> raw;
        std::vector<float> depth;
        const float near = 0.3F * std::min({step.x, step.y, step.z});
        for (int z = 0; z <= lattice.size[2]; ++z) {
            for (int y = 0; y <= lattice.size[1]; ++y) {
                for (int x = 0; x <= lattice.size[0]; ++x) {
                    const Vec3 p = lattice.origin + Vec3{step.x * static_cast<float>(x), step.y * static_cast<float>(y), step.z * static_cast<float>(z)};
                    raw.push_back(p);
                    depth.push_back(distance.isEmpty() ? 1.0F : distance.at(p));
                }
            }
        }
        lattice.nodes = raw;
        for (std::size_t i = 0; i < raw.size(); ++i) {
            if (depth[i] > -near && depth[i] < 2.0F * cell) {
                Vec3 p = raw[i];
                for (int turn = 0; turn < 3; ++turn) p = p - slopeAt(p) * distance.at(p);
                lattice.nodes[i] = p;
            }
        }
        for (int z = 0; z < lattice.size[2]; ++z) {
            for (int y = 0; y < lattice.size[1]; ++y) {
                for (int x = 0; x < lattice.size[0]; ++x) {
                    static constexpr int Five[2][5][4] = {{{0, 1, 2, 4}, {3, 2, 1, 7}, {5, 4, 7, 1}, {6, 7, 4, 2}, {1, 2, 4, 7}}, {{1, 0, 5, 3}, {2, 3, 6, 0}, {4, 5, 0, 6}, {7, 6, 3, 5}, {0, 3, 5, 6}}};
                    for (const auto& corners : Five[(x + y + z) & 1]) {
                        std::array<std::int32_t, 4> solid{};
                        bool inside = false;
                        for (std::size_t k = 0; k < 4; ++k) {
                            const int c = corners[k];
                            solid[k] = nodeAt(x + (c & 1), y + ((c >> 1) & 1), z + (c >> 2));
                            inside = inside || depth[static_cast<std::size_t>(solid[k])] <= -near;
                        }
                        if (inside) {
                            const auto at = [&](std::size_t k) { return raw[static_cast<std::size_t>(solid[k])]; };
                            if (dot(cross(at(1) - at(0), at(2) - at(0)), at(3) - at(0)) < 0.0F) std::swap(solid[2], solid[3]);
                            lattice.solids.push_back(solid);
                            lattice.cells.push_back(x + lattice.size[0] * (y + lattice.size[1] * z));
                        }
                    }
                }
            }
        }
        // What got too flat on the way goes back.
        const auto sixfold = [](const std::vector<Vec3>& nodes, const std::array<std::int32_t, 4>& s) {
            const Vec3 a = nodes[static_cast<std::size_t>(s[0])];
            return dot(cross(nodes[static_cast<std::size_t>(s[1])] - a, nodes[static_cast<std::size_t>(s[2])] - a), nodes[static_cast<std::size_t>(s[3])] - a);
        };
        for (int turn = 0; turn < 6; ++turn) {
            for (const auto& solid : lattice.solids) {
                if (sixfold(lattice.nodes, solid) < 0.15F * sixfold(raw, solid)) {
                    for (const std::int32_t node : solid) {
                        const auto n = static_cast<std::size_t>(node);
                        lattice.nodes[n] = turn == 5 ? raw[n] : (lattice.nodes[n] + raw[n]) * 0.5F;
                    }
                }
            }
        }
    }
    if (lattice.solids.empty()) {
        return; // no inside
    }

    const std::int32_t base = object->firstPoint;
    const auto number = static_cast<std::int32_t>(model_->objects.size());
    std::vector<std::int32_t> pointOf(lattice.nodes.size(), -1);
    std::vector<double> masses;
    std::vector<std::array<float, 9>> backs;
    std::map<std::array<std::int32_t, 3>, std::array<std::int32_t, 3>> open; // sides of one tetrahedron alone, sorted and as they look out
    double filled = 0.0;
    // Lame's numbers, and those with which stable Neo-Hookean is as stiff at rest (Smith et al. 2018).
    const float hooke = 0.5F * material.young / (1.0F + material.poisson);
    const float shear = 4.0F / 3.0F * hooke;
    const float bulk = material.young * material.poisson / ((1.0F + material.poisson) * (1.0F - 2.0F * material.poisson)) + 5.0F / 6.0F * hooke;
    std::vector<std::array<std::int32_t, 4>> solids;
    for (const auto& solid : lattice.solids) {
        std::array<std::int32_t, 4> own{};
        for (std::size_t k = 0; k < 4; ++k) {
            std::int32_t& point = pointOf[static_cast<std::size_t>(solid[k])];
            if (point < 0) {
                point = base + static_cast<std::int32_t>(masses.size());
                masses.push_back(0.0);
                const Vec3 p = lattice.nodes[static_cast<std::size_t>(solid[k])];
                Model::Point made{};
                const float rest[3] = {p.x, p.y, p.z};
                std::copy(std::begin(rest), std::end(rest), made.rest);
                made.body[0] = material.thickness;
                made.body[3] = 0.5F * material.drag; // it has a lee side
                made.links[0] = -1;
                made.links[3] = number;
                made.anchor = -1;
                made.friction = material.friction;
                made.damping = material.damping;
                model_->points.push_back(made);
                model_->speeds.push_back(material.velocity);
            }
            own[k] = point;
        }
        const auto at = [&](std::size_t k) { return lattice.nodes[static_cast<std::size_t>(solid[k])]; };
        std::array<float, 9> back{};
        double six = 0.0;
        if (!inverse3(at(1) - at(0), at(2) - at(0), at(3) - at(0), &back, &six)) {
            back = {};
        }
        const double room = std::abs(six) / 6.0;
        filled += room;
        for (const std::int32_t p : own) masses[static_cast<std::size_t>(p - base)] += room * 0.25;
        solids.push_back(own);
        backs.push_back(back);
        if (room > 0.0) {
            add(Model::Kind::Solid, own, {back[0], back[1], back[2], static_cast<float>(room), back[3], back[4], back[5], shear, back[6], back[7], back[8], bulk});
        }
        static constexpr std::size_t Sides[4][3] = {{0, 2, 1}, {0, 1, 3}, {0, 3, 2}, {1, 2, 3}};
        for (const auto& side : Sides) {
            const std::array<std::int32_t, 3> looks{own[side[0]], own[side[1]], own[side[2]]};
            std::array<std::int32_t, 3> sorted = looks;
            std::sort(sorted.begin(), sorted.end());
            const auto [known, isNew] = open.try_emplace(sorted, looks);
            if (!isNew) open.erase(known);
        }
    }
    // As heavy as it is, however well the tetrahedra fill it.
    const double density = static_cast<double>(material.weight) * (volume > 0.2 * filled ? volume / filled : 1.0);
    for (std::size_t i = 0; i < masses.size(); ++i) {
        const double mass = std::max(masses[i] * density, 1e-9);
        model_->points[static_cast<std::size_t>(base) + i].rest[3] = static_cast<float>(1.0 / mass);
        model_->mass += static_cast<float>(mass);
    }
    object->points = static_cast<std::int32_t>(masses.size());
    std::vector<std::array<std::int32_t, 3>> outside;
    for (const auto& [sorted, side] : open) {
        outside.push_back(side);
        for (const std::int32_t p : side) model_->points[static_cast<std::size_t>(p)].body[1] = std::max(Bubble * cell, 0.5F * material.thickness);
    }
    surround(outside, *object);

    // The mesh hangs on the tetrahedra it lies in, or is nearest to.
    std::unordered_map<std::int32_t, std::vector<std::int32_t>> inCell;
    for (std::size_t s = 0; s < solids.size(); ++s) inCell[lattice.cells[s]].push_back(static_cast<std::int32_t>(s));
    const float across[3] = {size.x / static_cast<float>(lattice.size[0] - 2), size.y / static_cast<float>(lattice.size[1] - 2), size.z / static_cast<float>(lattice.size[2] - 2)};
    std::vector<Model::Skin::Corner> corners(fine.points.size());
    std::vector<std::array<float, 9>> shapes(fine.points.size());
    for (std::size_t i = 0; i < fine.points.size(); ++i) {
        const Vec3 p = fine.points[i];
        const float off[3] = {p.x - lattice.origin.x, p.y - lattice.origin.y, p.z - lattice.origin.z};
        std::array<int, 3> middle{};
        for (std::size_t axis = 0; axis < 3; ++axis) middle[axis] = std::clamp(static_cast<int>(off[axis] / std::max(across[axis], 0.2F * cell)), 0, lattice.size[axis] - 1);
        float best = -std::numeric_limits<float>::max();
        for (int reach = 1; reach <= 3 && best < -1.0e30F; ++reach) {
            for (int k = 0; k < (2 * reach + 1) * (2 * reach + 1) * (2 * reach + 1); ++k) {
                const int side = 2 * reach + 1;
                const int x = middle[0] + k % side - reach;
                const int y = middle[1] + k / side % side - reach;
                const int z = middle[2] + k / (side * side) - reach;
                const auto found = inCell.find(x + lattice.size[0] * (y + lattice.size[1] * z));
                if (x < 0 || y < 0 || z < 0 || x >= lattice.size[0] || y >= lattice.size[1] || found == inCell.end()) continue;
                for (const std::int32_t s : found->second) {
                    const auto& back = backs[static_cast<std::size_t>(s)];
                    const auto& own = solids[static_cast<std::size_t>(s)];
                    const Vec3 d = p - restOf(model_->points[static_cast<std::size_t>(own[0])]);
                    const float b[3] = {back[0] * d.x + back[3] * d.y + back[6] * d.z, back[1] * d.x + back[4] * d.y + back[7] * d.z, back[2] * d.x + back[5] * d.y + back[8] * d.z};
                    const float a = 1.0F - b[0] - b[1] - b[2];
                    const float least = std::min({a, b[0], b[1], b[2]});
                    if (least > best) {
                        best = least;
                        corners[i] = {{own[0], own[1], own[2], own[3]}, {a, b[0], b[1], b[2]}};
                        shapes[i] = back;
                    }
                }
            }
        }
        if (best < -1.0e30F) corners[i] = {{base, base, base, base}, {1.0F, 0.0F, 0.0F, 0.0F}};
    }
    object->skin.mesh = fine.mesh(&object->skin.materials);
    for (const Fine::Vertex& vertex : fine.vertices) {
        object->skin.corners.push_back(corners[static_cast<std::size_t>(vertex.point)]);
        object->skin.backs.push_back(shapes[static_cast<std::size_t>(vertex.point)]);
    }
}

namespace {
// Of a curve from `from` to `to` that sags until it is `length` long.
std::vector<Vec3> sagging(const Vec3& from, const Vec3& to, float along, int parts) {
    const Vec3 chord = to - from;
    const float straight = length(chord);
    const Vec3 way = normalized(chord);
    Vec3 down = Vec3{0.0F, -1.0F, 0.0F} - way * dot(way, {0.0F, -1.0F, 0.0F});
    down = length(down) > 1e-3F ? normalized(down) : Vec3{1.0F, 0.0F, 0.0F};
    constexpr int Fine = 2048;
    const auto at = [&](float t, float deep) { return from + chord * t + down * (4.0F * deep * t * (1.0F - t)); };
    const auto lengthOf = [&](float deep) {
        float sum = 0.0F;
        for (int i = 0; i < Fine; ++i) sum += length(at(static_cast<float>(i + 1) / Fine, deep) - at(static_cast<float>(i) / Fine, deep));
        return sum;
    };
    float low = 0.0F;
    float high = along > straight * 1.00001F ? along : 0.0F;
    for (int i = 0; i < 40 && high > 0.0F; ++i) {
        const float middle = 0.5F * (low + high);
        (lengthOf(middle) < along ? low : high) = middle;
    }
    const float whole = lengthOf(low);
    std::vector<Vec3> points{from};
    float gone = 0.0F;
    for (int i = 0; i < Fine && static_cast<int>(points.size()) < parts; ++i) {
        const Vec3 a = at(static_cast<float>(i) / Fine, low);
        const Vec3 b = at(static_cast<float>(i + 1) / Fine, low);
        const float own = length(b - a);
        while (static_cast<int>(points.size()) < parts && gone + own >= whole * static_cast<float>(points.size()) / static_cast<float>(parts)) {
            points.push_back(a + (b - a) * ((whole * static_cast<float>(points.size()) / static_cast<float>(parts) - gone) / std::max(own, 1e-12F)));
        }
        gone += own;
    }
    points.resize(static_cast<std::size_t>(parts), to);
    points.push_back(to);
    return points;
}

struct Quaternion {
    float x = 0.0F;
    float y = 0.0F;
    float z = 0.0F;
    float w = 1.0F;
    Quaternion operator*(const Quaternion& o) const {
        return {w * o.x + x * o.w + y * o.z - z * o.y, w * o.y + y * o.w + z * o.x - x * o.z, w * o.z + z * o.w + x * o.y - y * o.x, w * o.w - x * o.x - y * o.y - z * o.z};
    }
};
Quaternion between(const Vec3& a, const Vec3& b) { // the shortest turn from one unit vector to another
    const Vec3 axis = cross(a, b);
    const float w = 1.0F + dot(a, b);
    if (w < 1e-6F) {
        const Vec3 any = normalized(std::abs(a.x) < 0.9F ? cross(a, {1.0F, 0.0F, 0.0F}) : cross(a, {0.0F, 1.0F, 0.0F}));
        return {any.x, any.y, any.z, 0.0F};
    }
    const float size = std::sqrt(dot(axis, axis) + w * w);
    return {axis.x / size, axis.y / size, axis.z / size, w / size};
}
} // namespace

void DeformableBuilder::addRope(const Material& material, const Vec3& from, const Vec3& to, float along, const std::vector<Hold>& holds, const RigidLayout* bodies,
                                const SimulationField* strength) {
    Model::Object object;
    object.kind = DeformableKind::Rope;
    object.firstPoint = static_cast<std::int32_t>(model_->points.size());
    object.firstRod = static_cast<std::int32_t>(model_->rods.size());
    along = std::max({along, length(to - from), 1e-3F});
    const int parts = std::clamp(static_cast<int>(std::lround(along / material.detail)), 1, 100000);
    const std::vector<Vec3> places = sagging(from, to, along, parts);
    const float own = along / static_cast<float>(parts);
    const float heavy = material.weight * own;
    const auto number = static_cast<std::int32_t>(model_->objects.size());
    object.points = parts + 1;
    object.rods = parts;
    for (int i = 0; i <= parts; ++i) {
        const float share = i == 0 || i == parts ? 0.5F : 1.0F;
        const Vec3 p = places[static_cast<std::size_t>(i)];
        Model::Point point{};
        const float rest[4] = {p.x, p.y, p.z, 1.0F / (heavy * share)};
        const float body[4] = {material.thickness, std::max(material.thickness, Bubble * own), 0.0F, material.drag};
        std::copy(std::begin(rest), std::end(rest), point.rest);
        std::copy(std::begin(body), std::end(body), point.body);
        point.links[0] = -1;
        point.links[3] = number;
        point.anchor = -1;
        point.friction = material.friction;
        point.damping = material.damping;
        point.area = 2.0F * material.thickness * own * share;
        model_->points.push_back(point);
        model_->speeds.push_back(material.velocity);
        model_->mass += heavy * share;
    }
    Vec3 way{0.0F, 0.0F, 1.0F};
    Quaternion turn;
    for (int i = 0; i < parts; ++i) {
        const Vec3 next = normalized(places[static_cast<std::size_t>(i) + 1] - places[static_cast<std::size_t>(i)]);
        turn = between(way, next) * turn;
        way = next;
        Model::Rod rod{};
        const float values[4] = {turn.x, turn.y, turn.z, turn.w};
        // More than it has: against that of its points it is nothing, but it says how stiff the
        // rope can get in a part of a frame.
        const float inertia = heavy * 0.25F * (own * own + material.thickness * material.thickness);
        std::copy(std::begin(values), std::end(values), rod.turn);
        rod.body[0] = 0.25F / inertia;
        rod.body[1] = own;
        rod.body[2] = material.damping;
        FieldPlace middle;
        middle.position = (places[static_cast<std::size_t>(i)] + places[static_cast<std::size_t>(i) + 1]) * 0.5F;
        rod.body[3] = strength ? std::max(strength->amountAt(middle), 0.0F) : 1.0F;
        const std::int32_t point = object.firstPoint + i;
        const std::int32_t links[4] = {-1, number, point, point + 1};
        std::copy(std::begin(links), std::end(links), rod.links);
        model_->rods.push_back(rod);
        const std::int32_t row = object.firstRod + i;
        add(Model::Kind::Rod, {point, point + 1, row, -1}, {own, material.stretch});
        if (i > 0) add(Model::Kind::Turn, {row - 1, row, -1, -1}, {own, material.bend, material.twist});
    }
    add(Model::Kind::Chain, {object.firstPoint, object.points, object.firstRod, object.rods}, {own, material.stretch, material.tear});
    object.skin.radius = material.thickness;
    object.skin.materials = {0};
    model_->objects.push_back(object);
    hold(holds, bodies, object);
}

// --- what holds them ---------------------------------------------------------------------

void DeformableBuilder::hold(const std::vector<Hold>& holds, const RigidLayout* bodies, const DeformableModel::Object& object) {
    const auto last = static_cast<std::size_t>(object.firstPoint + object.points);
    for (const Hold& by : holds) {
        const auto number = static_cast<std::int32_t>(model_->pins.size());
        Model::Pin pin;
        pin.row = by.row;
        pin.rest = by.rest;
        pin.object = static_cast<std::int32_t>(model_->objects.size()) - 1;
        Vec3 middle;
        for (auto i = static_cast<std::size_t>(object.firstPoint); i < last; ++i) {
            Model::Point& point = model_->points[i];
            const Vec3 at = transformPoint(by.back, restOf(point));
            const auto from = static_cast<std::int32_t>(i) - object.firstPoint;
            const bool rope = object.kind == DeformableKind::Rope;
            const std::int32_t held = by.clamps ? 1 : 0;
            const bool in = by.place == DeformablePinPlace::Sphere ? length(at) <= 0.5F
                            : by.place == DeformablePinPlace::Box  ? std::max({std::abs(at.x), std::abs(at.y), std::abs(at.z)}) <= 0.5F
                            : by.place == DeformablePinPlace::Start ? rope && from <= held
                                                                    : rope && from >= object.points - 1 - held;
            if (in && point.links[0] < 0) {
                point.links[0] = number;
                middle = middle + restOf(point);
                ++pin.points;
            }
        }
        if (pin.points > 0 && by.onBody && bodies) { // the nearest
            middle = middle * (1.0F / static_cast<float>(pin.points));
            float least = std::numeric_limits<float>::max();
            for (std::size_t s = 0; s < bodies->solids.size(); ++s) {
                for (std::size_t p = 0; bodies->solids[s] && p < bodies->solids[s]->pieces.size(); ++p) {
                    const RigidSolid::Piece& piece = bodies->solids[s]->pieces[p];
                    const Vec3 off{std::max({piece.low.x - middle.x, middle.x - piece.high.x, 0.0F}), std::max({piece.low.y - middle.y, middle.y - piece.high.y, 0.0F}),
                                   std::max({piece.low.z - middle.z, middle.z - piece.high.z, 0.0F})};
                    const float away = length(off) * 1.0e3F + length(piece.centre - middle);
                    if (away < least) {
                        least = away;
                        pin.solid = static_cast<std::int32_t>(s);
                        pin.piece = static_cast<std::int32_t>(p);
                    }
                }
            }
        }
        if (pin.solid >= 0) { // what is next to it
            Vec3 low = middle;
            Vec3 high = middle;
            const auto each = [&](const auto& what) {
                for (std::int32_t i = object.firstPoint; i < object.firstPoint + object.points; ++i) what(model_->points[static_cast<std::size_t>(i)]);
            };
            each([&](const Model::Point& point) {
                if (point.links[0] != number) return;
                const Vec3 at = restOf(point);
                low = {std::min(low.x, at.x), std::min(low.y, at.y), std::min(low.z, at.z)};
                high = {std::max(high.x, at.x), std::max(high.y, at.y), std::max(high.z, at.z)};
            });
            each([&](Model::Point& point) {
                const Vec3 at = restOf(point);
                const Vec3 off{std::max({low.x - at.x, at.x - high.x, 0.0F}), std::max({low.y - at.y, at.y - high.y, 0.0F}), std::max({low.z - at.z, at.z - high.z, 0.0F})};
                if (point.links[0] < 0 && length(off) < 4.0F * point.body[0]) point.links[0] = -2 - number;
            });
        }
        for (std::int32_t r = object.firstRod; by.clamps && r < object.firstRod + object.rods; ++r) {
            Model::Rod& rod = model_->rods[static_cast<std::size_t>(r)];
            const auto pinOf = [&](std::int32_t point) { return model_->points[static_cast<std::size_t>(point)].links[0]; };
            if (pinOf(rod.links[2]) == number && pinOf(rod.links[3]) == number) rod.links[0] = number;
        }
        model_->pins.push_back(pin);
    }
}

// No point of a cloth gets much farther from where it hangs than the way there is long: too
// few steps would stretch large ones like rubber (Kim et al. 2012). What its own stiffness
// lets it stretch under many times its weight stays free.
void DeformableBuilder::tether(const Material& material, const DeformableModel::Object& object) {
    using Way = std::pair<float, std::int32_t>;
    std::priority_queue<Way, std::vector<Way>, std::greater<>> waiting;
    std::vector<float> ways(static_cast<std::size_t>(object.points), std::numeric_limits<float>::max());
    std::vector<std::int32_t> anchors(ways.size(), -1);
    for (std::size_t i = 0; i < ways.size(); ++i) {
        const Model::Point& point = model_->points[static_cast<std::size_t>(object.firstPoint) + i];
        if (point.links[0] >= 0 && model_->pins[static_cast<std::size_t>(point.links[0])].solid < 0) {
            ways[i] = 0.0F;
            anchors[i] = object.firstPoint + static_cast<std::int32_t>(i);
            waiting.emplace(0.0F, static_cast<std::int32_t>(i));
        }
    }
    while (!waiting.empty()) {
        const auto [way, i] = waiting.top();
        waiting.pop();
        const auto here = static_cast<std::size_t>(i);
        if (way > ways[here]) continue;
        const Model::Point& point = model_->points[static_cast<std::size_t>(object.firstPoint) + here];
        for (std::int32_t k = 0; k < 2 * point.links[2]; ++k) {
            const std::int32_t other = model_->faces[static_cast<std::size_t>(2 * point.links[1] + k)];
            const auto there = static_cast<std::size_t>(other - object.firstPoint);
            const float longer = way + length(restOf(model_->points[static_cast<std::size_t>(other)]) - restOf(point));
            if (longer < ways[there]) {
                ways[there] = longer;
                anchors[there] = anchors[here];
                waiting.emplace(longer, other - object.firstPoint);
            }
        }
    }
    for (std::size_t i = 0; i < ways.size(); ++i) {
        if (anchors[i] >= 0 && ways[i] > 0.0F) {
            Model::Point& point = model_->points[static_cast<std::size_t>(object.firstPoint) + i];
            point.anchor = anchors[i];
            constexpr float Loads = 10.0F * 9.81F;
            point.body[2] = ways[i] * (1.01F + Loads * material.weight * ways[i] / material.stretch);
            // As a strip of it as wide as this point has cloth: hard ones would tear it apart round what lies in it.
            point.area = ways[i] * ways[i] * material.weight * point.rest[3] / material.stretch;
        }
    }
}

// Each constraint into the first batch in which nothing it moves is moved already.
DeformableModelHandle DeformableBuilder::finish() {
    Model& model = *model_;
    const std::size_t points = model.points.size();
    for (std::size_t kind = 0; kind < Model::Kinds; ++kind) {
        std::vector<Model::Constraint>& all = unsorted_[kind];
        if (kind == static_cast<std::size_t>(Model::Kind::Chain) && !all.empty()) { // no two have a point in common
            model.batches.push_back({Model::Kind::Chain, static_cast<std::int32_t>(model.constraints.size()), static_cast<std::int32_t>(all.size())});
            model.constraints.insert(model.constraints.end(), all.begin(), all.end());
            continue;
        }
        const auto rows = [&](const Model::Constraint& c, auto&& each) {
            const bool turns = kind == static_cast<std::size_t>(Model::Kind::Turn);
            for (std::size_t k = 0; k < 4; ++k) {
                if (c.at[k] >= 0) {
                    const bool rod = turns || (kind == static_cast<std::size_t>(Model::Kind::Rod) && k == 2);
                    each(static_cast<std::size_t>(c.at[k]) + (rod ? points : 0));
                }
            }
        };
        std::vector<std::vector<Model::Constraint>> batches;
        std::vector<std::vector<bool>> taken; // by batch, by row
        std::vector<std::array<std::uint64_t, 4>> masks(points + model.rods.size(), {0, 0, 0, 0}); // of the first 256 batches
        for (const Model::Constraint& c : all) {
            std::array<std::uint64_t, 4> used{0, 0, 0, 0};
            rows(c, [&](std::size_t row) {
                for (std::size_t w = 0; w < 4; ++w) used[w] |= masks[row][w];
            });
            std::size_t batch = 0;
            while (batch < 255 && (used[batch / 64] >> (batch % 64) & 1U) != 0) ++batch;
            while (batch >= 255 && batch < batches.size()) { // more at one point than any good mesh has
                if (taken.size() <= batch - 255) taken.resize(batch - 254, std::vector<bool>(masks.size(), false));
                bool is = false;
                rows(c, [&](std::size_t row) { is = is || taken[batch - 255][row]; });
                if (!is) break;
                ++batch;
            }
            if (batch >= batches.size()) batches.resize(batch + 1);
            batches[batch].push_back(c);
            rows(c, [&](std::size_t row) {
                if (batch < 255) {
                    masks[row][batch / 64] |= std::uint64_t(1) << (batch % 64);
                } else {
                    if (taken.size() <= batch - 255) taken.resize(batch - 254, std::vector<bool>(masks.size(), false));
                    taken[batch - 255][row] = true;
                }
            });
        }
        for (const std::vector<Model::Constraint>& batch : batches) {
            model.batches.push_back({static_cast<Model::Kind>(kind), static_cast<std::int32_t>(model.constraints.size()), static_cast<std::int32_t>(batch.size())});
            model.constraints.insert(model.constraints.end(), batch.begin(), batch.end());
        }
        all.clear();
    }
    for (const Model::Point& point : model.points) model.reach = std::max(model.reach, 2.0F * point.body[1]);
    Hasher64 hasher;
    hasher.addArray(model.points);
    hasher.addArray(model.rods);
    hasher.addArray(model.constraints);
    hasher.addArray(model.faces);
    for (const Vec3& speed : model.speeds) hasher.add(speed);
    for (const Model::Object& object : model.objects) {
        hasher.add(object.skin.mesh ? object.skin.mesh->contentHash : std::uint64_t(0));
        hasher.add(object.skin.radius);
    }
    model.key = hasher.value();
    return model_;
}
