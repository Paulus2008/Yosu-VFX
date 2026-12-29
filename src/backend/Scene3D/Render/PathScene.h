#pragma once

#include "SceneFrameData.h"

#include <array>
#include <cstdint>
#include <vector>

// What paths need of a scene besides the blocks of the rasteriser (SceneFrameData), as
// the GPU reads it (Shaders/PathTracing/blocks.glsl).

// std430, set 0 binding 6; one a draw.
struct PathDraw {
    static constexpr std::uint32_t None = 0xFFFFFFFFU;
    std::int32_t mesh = 0; // its buffer in the list of all
    std::uint32_t normals = 0; // the rest in words of it
    std::uint32_t uvs = 0;
    std::uint32_t tangents = None;
    std::uint32_t indices = 0;
    std::array<std::int32_t, TextureSlotCount> pictures{-1, -1, -1, -1, -1};
    std::int32_t emitter = -1;
    std::int32_t clamps = 0;
};
static_assert(sizeof(PathDraw) == 48, "std430 layout of PathDraw");

// std430, binding 7: a draw that shines.
struct PathEmitter {
    float ball[4]; // around it
    float power;   // luminance times area
    float area;
    std::uint32_t draw;
    std::uint32_t first; // of its triangles in PathEmitters::shares
    std::uint32_t count;
    std::uint32_t unused[3];
};
static_assert(sizeof(PathEmitter) == 48, "std430 layout of PathEmitter");

// std430, set 3 binding 0: a volume (Shaders/PathTracing/volumes.glsl).
struct PathVolume {
    float cellsFromWorld[16];
    float smoke[4];
    float fire[4];
    float shadow[4];
    float scatter[4];
    float moved[4];
    std::int32_t size[4];
    std::int32_t box[8]; // from the GPU
};
static_assert(sizeof(PathVolume) == 192, "std430 layout of PathVolume");
// std430, binding 1: the particles of a simulation (Shaders/PathTracing/crowds.glsl).
struct PathCrowd {
    static constexpr std::uint32_t InCrowd = 0x800000; // of the draw of a body: it is one
    float model[16];
    float later;
    float scale;
    std::int32_t particles;
    std::int32_t unused = 0;
};
static_assert(sizeof(PathCrowd) == 80, "std430 layout of PathCrowd");

struct PathEmitters {
    // Of more triangles the shares cost more than they save: paths find such by chance.
    static constexpr std::uint32_t MostTriangles = 1U << 15;
    static constexpr std::size_t Most = 256; // the strongest

    std::vector<PathEmitter> rows;
    std::vector<float> shares; // of the area of an emitter up to and with a triangle
    std::vector<std::int32_t> byDraw; // -1: none
};
// `meshes`: of the draws of `frame`, as they are seen (moved by depth maps or in between
// two frames).
PathEmitters pathEmittersOf(const SceneFrameData& frame, const std::vector<const MeshData*>& meshes);

// The vertices of a draw that changes its shape at the moment of `frame`: what the vertex
// shader of the rasteriser does with DrawRecord::relief.
MeshHandle meshBetween(const MeshData& mesh, const MeshData& next, float later);
