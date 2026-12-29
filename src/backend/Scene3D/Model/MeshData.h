#pragma once

#include "backend/Scene3D/Math/Matrix4.h"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

// A range of the index buffer that shares one material (OBJ usemtl, FBX
// material slot, USD GeomSubset).
struct SubMesh {
    std::uint32_t firstIndex = 0;
    std::uint32_t indexCount = 0;
    std::string material;
};

// Import default for computed normals: smooth below, hard above 60 degrees
// (a cube stays a cube, a sphere stays round).
inline constexpr float DefaultNormalCrease = 60.0F;

// Triangle mesh as structure of arrays: one tightly packed float stream per
// attribute, exactly what the GPU binds as separate vertex buffers (no
// interleaving, no padding; a missing stream is simply empty). Every loader
// produces this form in the internal convention (right-handed, Y up,
// metres), so nothing downstream knows the source format.
//
//  positions  3 floats per vertex (required)
//  normals    3 floats per vertex (empty = computeNormals() or flat)
//  uvs        2 floats per vertex (empty = none)
//  tangents   4 floats per vertex: the direction of +u in the surface and the
//             side of +v (+1 / -1); only where a normal map needs them
//             (withTangents())
//  indices    3 per triangle, counter-clockwise front faces
//
// Meshes are immutable once built and shared by shared_ptr between scenes,
// merges, caches and the GPU mesh cache: a merge copies pointers, never
// vertices. `contentHash` identifies the content (GPU cache key).
struct MeshData {
    std::vector<float> positions;
    std::vector<float> normals;
    std::vector<float> uvs;
    std::vector<float> tangents;
    std::vector<std::uint32_t> indices;
    std::vector<SubMesh> subMeshes;
    Vec3 boundsMin;
    Vec3 boundsMax;
    std::uint64_t contentHash = 0;

    std::size_t vertexCount() const noexcept { return positions.size() / 3; }
    std::size_t triangleCount() const noexcept { return indices.size() / 3; }
    bool hasNormals() const noexcept { return normals.size() == positions.size(); }
    bool hasUvs() const noexcept { return uvs.size() / 2 == vertexCount() && !uvs.empty(); }
    bool hasTangents() const noexcept { return tangents.size() / 4 == vertexCount() && !tangents.empty(); }
    // Bytes the streams occupy (GPU upload size).
    std::size_t byteSize() const noexcept;

    // Area-weighted normals from the triangles. Faces that bend by more
    // than `creaseDegrees` against each other do not share a normal: their
    // corners become separate vertices (hard edge; positions and uvs are
    // copied). 180 = smooth across every shared vertex.
    void computeNormals(float creaseDegrees = DefaultNormalCrease);
    // Bounds and content hash from the streams; call after any change.
    void finalize();
    // Consistency: complete triangles, indices in range, stream lengths,
    // sub-meshes inside the index buffer. False with a reason.
    bool validate(std::string* error) const;

    // Applies `matrix` to positions (points) and normals (inverse
    // transpose, renormalised) and flips the triangle winding when the
    // matrix mirrors (negative determinant). Then finalize().
    void transform(const Mat4& matrix);
};

using MeshHandle = std::shared_ptr<const MeshData>;

// The mesh with tangents as MikkTSpace defines them, what normal maps are baked
// for: per corner in the plane of the vertex normal, weighted by the angle of
// the corner, never averaged across mirrored uvs (such corners become separate
// vertices). The mesh itself if it has some already or lacks normals or uvs.
MeshHandle withTangents(const MeshHandle& mesh);

// Procedural primitives, already finalised (centred at the origin, Y up,
// metres): a unit cube (1 m edges), a plane on XZ (1 x 1 m, facing +Y), a
// UV sphere of radius 0.5 m.
namespace MeshPrimitives {
MeshHandle cube();
MeshHandle plane();
MeshHandle sphere(int segments = 32, int rings = 16);
// A plane on XY, 1 x 1 m, facing +Z, of columns x rows cells (cards). Shared by
// all that ask for the same grid.
MeshHandle grid(int columns, int rows);
} // namespace MeshPrimitives
