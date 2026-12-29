#include "MeshData.h"

#include "Hash64.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <map>
#include <mutex>

std::size_t MeshData::byteSize() const noexcept {
    return (positions.size() + normals.size() + uvs.size() + tangents.size()) * sizeof(float) +
           indices.size() * sizeof(std::uint32_t);
}

void MeshData::computeNormals(float creaseDegrees) {
    const std::size_t vertices = vertexCount();
    const std::size_t triangles = indices.size() / 3;
    const auto positionOf = [this](std::uint32_t i) {
        return Vec3{positions[i * 3], positions[i * 3 + 1], positions[i * 3 + 2]};
    };
    // Area-weighted face normals (length = 2 * area); degenerate (also
    // numerically: sine below 1e-5) or broken triangles get zero and
    // contribute nothing.
    std::vector<Vec3> face(triangles);
    for (std::size_t t = 0; t < triangles; ++t) {
        const std::uint32_t i0 = indices[t * 3];
        const std::uint32_t i1 = indices[t * 3 + 1];
        const std::uint32_t i2 = indices[t * 3 + 2];
        if (i0 < vertices && i1 < vertices && i2 < vertices) {
            const Vec3 e1 = positionOf(i1) - positionOf(i0);
            const Vec3 e2 = positionOf(i2) - positionOf(i0);
            const Vec3 n = cross(e1, e2);
            // Relative to the edges: a sliver from float rounding (sin(pi)
            // at a sphere pole) has no meaningful direction.
            if (dot(n, n) > 1e-10F * dot(e1, e1) * dot(e2, e2)) {
                face[t] = n;
            }
        }
    }
    if (creaseDegrees >= 180.0F) {
        // Smooth across every shared vertex.
        normals.assign(positions.size(), 0.0F);
        for (std::size_t t = 0; t < triangles; ++t) {
            for (int k = 0; k < 3; ++k) {
                const std::uint32_t i = indices[t * 3 + static_cast<std::size_t>(k)];
                if (i < vertices) {
                    normals[i * 3] += face[t].x;
                    normals[i * 3 + 1] += face[t].y;
                    normals[i * 3 + 2] += face[t].z;
                }
            }
        }
        for (std::size_t v = 0; v < vertices; ++v) {
            const Vec3 n = normalized({normals[v * 3], normals[v * 3 + 1], normals[v * 3 + 2]});
            normals[v * 3] = n.x;
            normals[v * 3 + 1] = n.y;
            normals[v * 3 + 2] = n.z;
        }
        return;
    }

    // With a crease: a corner averages only the faces around its vertex
    // that bend less than the angle against its own face; corners of one
    // vertex with different results become separate vertices (hard edge).
    const float cosCrease = std::cos(std::max(creaseDegrees, 0.0F) * 3.14159265358979323846F / 180.0F);
    std::vector<Vec3> unit(triangles);
    for (std::size_t t = 0; t < triangles; ++t) {
        unit[t] = normalized(face[t]);
    }
    // Vertex -> incident triangles (CSR: offsets + one flat list).
    std::vector<std::uint32_t> offsets(vertices + 1, 0);
    for (const std::uint32_t i : indices) {
        if (i < vertices) {
            ++offsets[i + 1];
        }
    }
    for (std::size_t v = 0; v < vertices; ++v) {
        offsets[v + 1] += offsets[v];
    }
    std::vector<std::uint32_t> incident(offsets[vertices]);
    std::vector<std::uint32_t> fill(offsets.begin(), offsets.end() - 1);
    for (std::size_t c = 0; c < triangles * 3; ++c) {
        const std::uint32_t i = indices[c];
        if (i < vertices) {
            incident[fill[i]++] = static_cast<std::uint32_t>(c / 3);
        }
    }

    const bool uvStream = hasUvs();
    normals.assign(positions.size(), 0.0F);
    std::vector<bool> used(vertices, false);
    // Extra vertices made for one original vertex, to reuse equal normals.
    std::vector<std::vector<std::uint32_t>> splits(vertices);
    const auto normalAt = [this](std::uint32_t i) { return Vec3{normals[i * 3], normals[i * 3 + 1], normals[i * 3 + 2]}; };
    for (std::size_t c = 0; c < triangles * 3; ++c) {
        const std::uint32_t v = indices[c];
        if (v >= vertices) {
            continue;
        }
        const Vec3& own = unit[c / 3];
        // A degenerate face (a pole of a UV sphere) has no direction of its
        // own: its corner takes the smooth mean and shares the vertex.
        const bool degenerate = dot(own, own) < 0.5F;
        Vec3 sum;
        for (std::uint32_t k = offsets[v]; k < offsets[v + 1]; ++k) {
            const std::uint32_t s = incident[k];
            if (degenerate || dot(unit[s], own) >= cosCrease) {
                sum = sum + face[s];
            }
        }
        const Vec3 n = normalized(sum);
        if (!used[v]) {
            used[v] = true;
            normals[v * 3] = n.x;
            normals[v * 3 + 1] = n.y;
            normals[v * 3 + 2] = n.z;
            continue;
        }
        std::uint32_t target = UINT32_MAX;
        if (dot(normalAt(v), n) > 0.9999F) {
            target = v;
        }
        for (const std::uint32_t candidate : splits[v]) {
            if (target == UINT32_MAX && dot(normalAt(candidate), n) > 0.9999F) {
                target = candidate;
            }
        }
        if (target == UINT32_MAX) {
            target = static_cast<std::uint32_t>(vertexCount());
            positions.insert(positions.end(), {positions[v * 3], positions[v * 3 + 1], positions[v * 3 + 2]});
            normals.insert(normals.end(), {n.x, n.y, n.z});
            if (uvStream) {
                uvs.insert(uvs.end(), {uvs[v * 2], uvs[v * 2 + 1]});
            }
            splits[v].push_back(target);
        }
        indices[c] = target;
    }
}

void MeshData::finalize() {
    if (positions.empty()) {
        boundsMin = boundsMax = {};
    } else {
        constexpr float big = std::numeric_limits<float>::max();
        boundsMin = {big, big, big};
        boundsMax = {-big, -big, -big};
        for (std::size_t i = 0; i + 2 < positions.size(); i += 3) {
            boundsMin = {std::min(boundsMin.x, positions[i]), std::min(boundsMin.y, positions[i + 1]),
                         std::min(boundsMin.z, positions[i + 2])};
            boundsMax = {std::max(boundsMax.x, positions[i]), std::max(boundsMax.y, positions[i + 1]),
                         std::max(boundsMax.z, positions[i + 2])};
        }
    }
    if (subMeshes.empty() && !indices.empty()) {
        subMeshes.push_back({0, static_cast<std::uint32_t>(indices.size()), {}});
    }
    Hasher64 hasher;
    hasher.addArray(positions);
    hasher.addArray(normals);
    hasher.addArray(uvs);
    hasher.addArray(tangents);
    hasher.addArray(indices);
    for (const SubMesh& sub : subMeshes) {
        hasher.add(sub.firstIndex);
        hasher.add(sub.indexCount);
        hasher.addString(sub.material);
    }
    contentHash = hasher.value();
}

bool MeshData::validate(std::string* error) const {
    const auto fail = [error](const char* reason) {
        if (error) {
            *error = reason;
        }
        return false;
    };
    if (positions.size() % 3 != 0) {
        return fail("positions are not a multiple of 3 floats");
    }
    if (!normals.empty() && normals.size() != positions.size()) {
        return fail("normal count differs from the vertex count");
    }
    if (!uvs.empty() && uvs.size() / 2 != vertexCount()) {
        return fail("uv count differs from the vertex count");
    }
    if (!tangents.empty() && tangents.size() / 4 != vertexCount()) {
        return fail("tangent count differs from the vertex count");
    }
    if (indices.size() % 3 != 0) {
        return fail("indices do not form complete triangles");
    }
    const std::size_t vertices = vertexCount();
    for (const std::uint32_t index : indices) {
        if (index >= vertices) {
            return fail("index out of range");
        }
    }
    for (const SubMesh& sub : subMeshes) {
        if (static_cast<std::size_t>(sub.firstIndex) + sub.indexCount > indices.size() ||
            sub.indexCount % 3 != 0) {
            return fail("sub-mesh outside the index buffer");
        }
    }
    return true;
}

void MeshData::transform(const Mat4& matrix) {
    for (std::size_t i = 0; i + 2 < positions.size(); i += 3) {
        const Vec3 p = transformPoint(matrix, {positions[i], positions[i + 1], positions[i + 2]});
        positions[i] = p.x;
        positions[i + 1] = p.y;
        positions[i + 2] = p.z;
    }
    const Mat4 normalTransform = normalMatrix(matrix);
    for (std::size_t i = 0; i + 2 < normals.size(); i += 3) {
        const Vec3 n = normalized(
            transformVector(normalTransform, {normals[i], normals[i + 1], normals[i + 2]}));
        normals[i] = n.x;
        normals[i + 1] = n.y;
        normals[i + 2] = n.z;
    }
    const bool mirrors = determinant3(matrix) < 0.0F;
    for (std::size_t i = 0; i + 3 < tangents.size(); i += 4) {
        const Vec3 t = normalized(transformVector(matrix, {tangents[i], tangents[i + 1], tangents[i + 2]}));
        tangents[i] = t.x;
        tangents[i + 1] = t.y;
        tangents[i + 2] = t.z;
        tangents[i + 3] *= mirrors ? -1.0F : 1.0F;
    }
    if (mirrors) {
        for (std::size_t t = 0; t + 2 < indices.size(); t += 3) {
            std::swap(indices[t + 1], indices[t + 2]);
        }
    }
    finalize();
}

MeshHandle withTangents(const MeshHandle& mesh) {
    if (!mesh || mesh->hasTangents() || !mesh->hasNormals() || !mesh->hasUvs()) {
        return mesh;
    }
    auto result = std::make_shared<MeshData>(*mesh);
    MeshData& m = *result;
    const std::size_t vertices = m.vertexCount();
    const auto vec3 = [](const std::vector<float>& stream, std::uint32_t i) {
        return Vec3{stream[i * 3], stream[i * 3 + 1], stream[i * 3 + 2]};
    };
    // Sums per vertex and side of the uvs (0: as they are, 1: mirrored).
    std::vector<Vec3> sums(vertices * 2);
    std::vector<std::uint8_t> sides(m.indices.size(), 0);
    for (std::size_t c = 0; c + 2 < m.indices.size(); c += 3) {
        const std::uint32_t* corner = &m.indices[c];
        const Vec3 e1 = vec3(m.positions, corner[1]) - vec3(m.positions, corner[0]);
        const Vec3 e2 = vec3(m.positions, corner[2]) - vec3(m.positions, corner[0]);
        const float u1 = m.uvs[corner[1] * 2] - m.uvs[corner[0] * 2];
        const float v1 = m.uvs[corner[1] * 2 + 1] - m.uvs[corner[0] * 2 + 1];
        const float u2 = m.uvs[corner[2] * 2] - m.uvs[corner[0] * 2];
        const float v2 = m.uvs[corner[2] * 2 + 1] - m.uvs[corner[0] * 2 + 1];
        const float area = u1 * v2 - u2 * v1;
        const std::uint8_t side = area < 0.0F ? 1 : 0;
        for (std::size_t k = 0; k < 3; ++k) {
            sides[c + k] = side;
        }
        const Vec3 along = (e1 * v2 - e2 * v1) * (side == 1 ? -1.0F : 1.0F);
        if (area == 0.0F || !(dot(along, along) > 0.0F)) {
            continue; // no uvs to follow here
        }
        for (std::size_t k = 0; k < 3; ++k) {
            const std::uint32_t v = corner[k];
            const Vec3 n = vec3(m.normals, v);
            const auto inPlane = [&n](const Vec3& d) { return normalized(d - n * dot(n, d)); };
            const Vec3 here = vec3(m.positions, v);
            const Vec3 a = inPlane(vec3(m.positions, corner[(k + 1) % 3]) - here);
            const Vec3 b = inPlane(vec3(m.positions, corner[(k + 2) % 3]) - here);
            const float angle = std::acos(std::clamp(dot(a, b), -1.0F, 1.0F));
            sums[v * 2 + side] = sums[v * 2 + side] + inPlane(along) * angle;
        }
    }
    m.tangents.assign(vertices * 4, 0.0F);
    std::vector<std::uint8_t> taken(vertices, 0); // 0 free, else its side + 1
    std::vector<std::uint32_t> mirrored(vertices, UINT32_MAX);
    const auto write = [&m](std::size_t v, const Vec3& sum, std::uint8_t side) {
        const Vec3 n{m.normals[v * 3], m.normals[v * 3 + 1], m.normals[v * 3 + 2]};
        Vec3 t = normalized(sum);
        if (!(dot(t, t) > 0.5F)) { // nothing to go by: any direction in the plane
            t = normalized(cross(std::abs(n.y) < 0.9F ? Vec3{0, 1, 0} : Vec3{1, 0, 0}, n));
        }
        const float out[4] = {t.x, t.y, t.z, side == 1 ? -1.0F : 1.0F};
        std::copy(std::begin(out), std::end(out), m.tangents.begin() + static_cast<std::ptrdiff_t>(v * 4));
    };
    for (std::size_t c = 0; c < m.indices.size(); ++c) {
        const std::uint32_t v = m.indices[c];
        const std::uint8_t side = sides[c];
        if (taken[v] == 0) {
            taken[v] = static_cast<std::uint8_t>(side + 1);
            write(v, sums[v * 2 + side], side);
        } else if (taken[v] != side + 1) {
            if (mirrored[v] == UINT32_MAX) {
                const std::size_t added = m.vertexCount();
                mirrored[v] = static_cast<std::uint32_t>(added);
                for (std::size_t k = 0; k < 3; ++k) {
                    m.positions.push_back(m.positions[v * 3 + k]);
                    m.normals.push_back(m.normals[v * 3 + k]);
                }
                m.uvs.push_back(m.uvs[v * 2]);
                m.uvs.push_back(m.uvs[v * 2 + 1]);
                m.tangents.resize(m.tangents.size() + 4);
                write(added, sums[v * 2 + side], side);
            }
            m.indices[c] = mirrored[v];
        }
    }
    m.finalize();
    return result;
}

namespace MeshPrimitives {

namespace {

void addVertex(MeshData& mesh, const Vec3& p, const Vec3& n, float u, float v) {
    mesh.positions.insert(mesh.positions.end(), {p.x, p.y, p.z});
    mesh.normals.insert(mesh.normals.end(), {n.x, n.y, n.z});
    mesh.uvs.insert(mesh.uvs.end(), {u, v});
}

} // namespace

MeshHandle cube() {
    static const MeshHandle shared = [] {
        auto mesh = std::make_shared<MeshData>();
        // Six faces with their own normals (flat shading): normal, u axis, v axis.
        const Vec3 faces[6][3] = {
            {{1, 0, 0}, {0, 0, -1}, {0, 1, 0}},  {{-1, 0, 0}, {0, 0, 1}, {0, 1, 0}},
            {{0, 1, 0}, {1, 0, 0}, {0, 0, -1}},  {{0, -1, 0}, {1, 0, 0}, {0, 0, 1}},
            {{0, 0, 1}, {1, 0, 0}, {0, 1, 0}},   {{0, 0, -1}, {-1, 0, 0}, {0, 1, 0}}};
        for (const auto& face : faces) {
            const Vec3 n = face[0];
            const Vec3 u = face[1];
            const Vec3 v = face[2];
            const auto base = static_cast<std::uint32_t>(mesh->vertexCount());
            const Vec3 centre = n * 0.5F;
            addVertex(*mesh, centre - u * 0.5F - v * 0.5F, n, 0.0F, 0.0F);
            addVertex(*mesh, centre + u * 0.5F - v * 0.5F, n, 1.0F, 0.0F);
            addVertex(*mesh, centre + u * 0.5F + v * 0.5F, n, 1.0F, 1.0F);
            addVertex(*mesh, centre - u * 0.5F + v * 0.5F, n, 0.0F, 1.0F);
            mesh->indices.insert(mesh->indices.end(),
                                 {base, base + 1, base + 2, base, base + 2, base + 3});
        }
        mesh->finalize();
        return MeshHandle(std::move(mesh));
    }();
    return shared;
}

MeshHandle plane() {
    static const MeshHandle shared = [] {
        auto mesh = std::make_shared<MeshData>();
        const Vec3 n{0, 1, 0};
        addVertex(*mesh, {-0.5F, 0, 0.5F}, n, 0, 0);
        addVertex(*mesh, {0.5F, 0, 0.5F}, n, 1, 0);
        addVertex(*mesh, {0.5F, 0, -0.5F}, n, 1, 1);
        addVertex(*mesh, {-0.5F, 0, -0.5F}, n, 0, 1);
        mesh->indices = {0, 1, 2, 0, 2, 3};
        mesh->finalize();
        return MeshHandle(std::move(mesh));
    }();
    return shared;
}

namespace {

MeshHandle buildSphere(int segments, int rings) {
    auto mesh = std::make_shared<MeshData>();
    constexpr float pi = 3.14159265358979323846F;
    for (int r = 0; r <= rings; ++r) {
        const float v = static_cast<float>(r) / static_cast<float>(rings);
        const float theta = v * pi; // 0 at the north pole
        for (int s = 0; s <= segments; ++s) {
            const float u = static_cast<float>(s) / static_cast<float>(segments);
            const float phi = u * 2.0F * pi;
            const Vec3 n{std::sin(theta) * std::sin(phi), std::cos(theta),
                         std::sin(theta) * std::cos(phi)};
            addVertex(*mesh, n * 0.5F, n, u, 1.0F - v);
        }
    }
    const auto stride = static_cast<std::uint32_t>(segments + 1);
    for (int r = 0; r < rings; ++r) {
        for (int s = 0; s < segments; ++s) {
            const std::uint32_t a = static_cast<std::uint32_t>(r) * stride + static_cast<std::uint32_t>(s);
            const std::uint32_t b = a + stride;
            mesh->indices.insert(mesh->indices.end(), {a, b, a + 1, a + 1, b, b + 1});
        }
    }
    mesh->finalize();
    return mesh;
}

MeshHandle buildGrid(int columns, int rows) {
    auto mesh = std::make_shared<MeshData>();
    for (int y = 0; y <= rows; ++y) {
        const float v = static_cast<float>(y) / static_cast<float>(rows);
        for (int x = 0; x <= columns; ++x) {
            const float u = static_cast<float>(x) / static_cast<float>(columns);
            addVertex(*mesh, {u - 0.5F, v - 0.5F, 0.0F}, {0, 0, 1}, u, v);
        }
    }
    const auto stride = static_cast<std::uint32_t>(columns + 1);
    for (std::uint32_t y = 0; y < static_cast<std::uint32_t>(rows); ++y) {
        for (std::uint32_t x = 0; x < static_cast<std::uint32_t>(columns); ++x) {
            const std::uint32_t a = y * stride + x;
            mesh->indices.insert(mesh->indices.end(), {a, a + 1, a + stride + 1, a, a + stride + 1, a + stride});
        }
    }
    mesh->finalize();
    return mesh;
}

} // namespace

MeshHandle grid(int columns, int rows) {
    columns = std::clamp(columns, 1, 1024);
    rows = std::clamp(rows, 1, 1024);
    static std::mutex mutex;
    constexpr std::size_t MostGrids = 8; // up to 4 MB each
    static std::map<std::pair<int, int>, MeshHandle> known;
    static const MeshHandle flat = buildGrid(1, 1); // most cards
    if (columns == 1 && rows == 1) {
        return flat;
    }
    const std::lock_guard<std::mutex> lock(mutex);
    if (known.size() >= MostGrids && known.count({columns, rows}) == 0) {
        known.clear(); // who uses one keeps it
    }
    MeshHandle& shared = known[{columns, rows}];
    if (!shared) {
        shared = buildGrid(columns, rows);
    }
    return shared;
}

MeshHandle sphere(int segments, int rings) {
    segments = std::clamp(segments, 3, 512);
    rings = std::clamp(rings, 2, 256);
    // The default sphere (Mesh 3D) is shared like cube and plane: every
    // evaluation of a recipe would otherwise rebuild and rehash it.
    if (segments == 32 && rings == 16) {
        static const MeshHandle shared = buildSphere(32, 16);
        return shared;
    }
    return buildSphere(segments, rings);
}

} // namespace MeshPrimitives
