// What a path needs of the scene, set 0 behind the blocks of the rasteriser
// (Scene3D/scene.glsl), and the lists of meshes and pictures. The C++ side is
// Scene3D/Render/PathScene.h and RenderCore/PathTracing/PathRender.cpp.

struct PathDraw {
    int mesh;       // its buffer among `meshes`
    uint normals;   // where the streams begin, in words
    uint uvs;
    uint tangents;  // None: there are none
    uint indices;   // the first of the draw
    int pictures[5]; // by TextureSlot among `pictures`, -1 = none
    int emitter;    // its row, -1 = found by chance alone
    int clamps;     // its pictures end at their edge
};
// A draw that shines, chosen as often as it is bright from where one stands.
struct Emitter {
    vec4 ball;   // around it
    float power; // luminance times area
    float area;
    uint draw;
    uint first;  // of its triangles in `shares`: the sum of their areas so far, 1 at the last
    uint count;
    uint pad0, pad1, pad2;
};
// Sums over the samples of a pixel.
struct PixelSum {
    vec4 color;  // premultiplied
    vec4 albedo; // of the first surface; the square of the luminance
    vec4 normal; // and one over the distance (linear on the screen where a surface is flat)
};
const uint None = 0xFFFFFFFFu;

layout(std140, set = 0, binding = 5) uniform Path {
    mat4 cameraWorld;
    vec4 lens;       // half width and height of the picture one metre away, near, far
    vec4 background; // straight
    ivec4 counts;    // bounces, emitters, lights with a body, 1 = shadow catchers are there
    ivec4 sky;       // 1 = the environment is there, 1 = it casts shadows, where the bodies begin (0 = none), volumes
    vec4 limits;     // brightest indirect light, metres a pixel covers at one metre, 1 = there is water, 1 = there are glowing particles
} path;
layout(std430, set = 0, binding = 6) readonly buffer PathDraws { PathDraw pathDraws[]; };
layout(std430, set = 0, binding = 7) readonly buffer Emitters { Emitter emitters[]; };
layout(std430, set = 0, binding = 8) readonly buffer Shares { float shares[]; };
layout(std430, set = 0, binding = 9) readonly buffer SkyTree { float skyTree[]; };
layout(std430, set = 0, binding = 10) buffer Sums { PixelSum sums[]; };
layout(std430, set = 0, binding = 11) buffer Catchers { vec4 catchers[]; };
layout(set = 0, binding = 12) uniform sampler2D environmentPicture;
layout(set = 0, binding = 13) uniform sampler tiled;
layout(set = 0, binding = 14) uniform sampler clamped;

layout(std430, set = 1, binding = 0) readonly buffer Meshes { uint words[]; } meshes[];
layout(set = 2, binding = 0) uniform texture2D pictures[];

layout(push_constant) uniform Slice {
    ivec2 first; // pixel
    ivec2 size;
    int sample_; // the first
    int samples;
    int moments; // of motion blur: samples take turns, all of a slice are of one
} slice;

float luminance(vec3 c) { return dot(c, vec3(0.2126, 0.7152, 0.0722)); }
vec3 unit(vec3 v) {
    float square = dot(v, v);
    return square > 0.0 ? v * inversesqrt(square) : v;
}
uint wordOf(int mesh, uint at) { return meshes[nonuniformEXT(mesh)].words[at]; }
vec3 vec3Of(int mesh, uint at) {
    return uintBitsToFloat(uvec3(wordOf(mesh, at), wordOf(mesh, at + 1u), wordOf(mesh, at + 2u)));
}
vec2 vec2Of(int mesh, uint at) { return uintBitsToFloat(uvec2(wordOf(mesh, at), wordOf(mesh, at + 1u))); }
vec4 vec4Of(int mesh, uint at) { return vec4(vec3Of(mesh, at), uintBitsToFloat(wordOf(mesh, at + 3u))); }
uvec3 cornersOf(PathDraw d, uint triangle) {
    uint at = d.indices + triangle * 3u;
    return uvec3(wordOf(d.mesh, at), wordOf(d.mesh, at + 1u), wordOf(d.mesh, at + 2u));
}
