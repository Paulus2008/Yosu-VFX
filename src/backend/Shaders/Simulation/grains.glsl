// What the passes of sand and snow share (RenderCore/Granular/GranularSolver.h): the
// material point method (MLS-MPM; Hu et al. 2018). Places are counted in cells, speeds
// on the grid in cells a part of a step.
//
// Only blocks of 8^3 nodes round the grains have memory. Grains write with whole numbers,
// so nothing depends on their order: the same steps give the same bits.

#include "simulation.glsl"

layout(std430, set = 0, binding = 7) buffer Grains { float grains[]; };
layout(std430, set = 0, binding = 8) buffer Head { uint head[]; };
layout(std430, set = 0, binding = 9) buffer Blocks { uint blocks[]; };  // by block its place + 1; then by place the block
layout(std430, set = 0, binding = 10) buffer Nodes { ivec4 nodes[]; };  // weight and momentum, then the speed as floats
layout(std430, set = 0, binding = 11) buffer Solid { vec4 solid[]; };   // 2 a node: normal, friction; velocity, whose
layout(std430, set = 0, binding = 12) buffer White { uint words[]; };   // the particles that are seen
layout(std430, set = 0, binding = 13) buffer Pushes { uint pushes[]; }; // 24 a body
#include "chunks.glsl"

layout(push_constant) uniform Pass {
    vec4 origin;  // of the grid; voxel
    ivec4 size;   // nodes; room for so many grains
    ivec4 range;  // first force, forces, first collider, colliders
    float dt;     // of a part
    float time;   // seconds since the start
    float begun;  // where in the frame the part begins and ends
    float ended;
    float frame;  // seconds
    int walls;    // closed sides, a bit each: -x +x -y +y -z +z
    int number;   // by the pass
    int emitter;  // GrainNumbers
    float a[8];
    uint base;    // of the particles that are seen
    uint span;
    uint places;  // blocks there is room for
    uint unused;  // nodes past the upper rim that only fill up blocks: 3 bits an axis
} pass;

#include "matter.glsl"

// Of `head`.
const int GrainCount = 0;
const int Lost = 1; // blocks there was no room for
const int BlockCount = 2;
const int GrainArguments = 4;
const int BlockArguments = 8;

// Of the emitter: what is the same for all grains (SimulationStep, grainsOf).
struct Numbers {
    float shear;    // Lame's numbers / density, m^2 / s^2
    float bulk;
    float slide;    // sand: how much it resists sliding, by how hard it is pressed
    float cohesion; // sand: the stretch it bears
    float pressed;  // snow: the least and the most a cell is strained before it gives way
    float stretched;
    float harder;   // snow: with how much it was pressed
    bool snow;
    float rub;      // friction at the walls
};
Numbers numbers() {
    EmitterRecord e = emitters[pass.emitter];
    return Numbers(e.shape.x, e.shape.y, e.shape.z, e.shape.w, e.direction.x, e.direction.y, e.direction.z, e.direction.w > 0.5, e.spread.x);
}

const float WeightUnit = 1048576.0;
const float MomentumUnit = 16777216.0;
const float PushUnit = 65536.0;
const float ShellUnit = 1024.0;
const float Rim = 3.0;        // nodes outside of the walls
const float Fastest = 0.4;    // cells a part: a block stays right for GranularSolver::Kept parts
const float Hardest = 5.0;    // snow gets no harder than this; the solver counts on it
const float Gone = -1e30;

float upperWall(int part) { return float(pass.size[part] - int((pass.unused >> (3 * part)) & 7u)) - Rim; }

ivec3 blocksAcross() { return pass.size.xyz / 8; }
int blockTotal() { return blocksAcross().x * blocksAcross().y * blocksAcross().z; }
int blockAt(ivec3 b) { return b.x + blocksAcross().x * (b.y + blocksAcross().y * b.z); }
bool isInside(ivec3 p) { return all(greaterThanEqual(p, ivec3(0))) && all(lessThan(p, pass.size.xyz)); }
// Of a node of the grid in `nodes`; -1: it has no memory.
int nodeAt(ivec3 p) {
    if (!isInside(p)) return -1;
    int place = int(blocks[blockAt(p >> 3)]) - 1;
    ivec3 q = p & 7;
    return place < 0 ? -1 : place * 512 + q.x + 8 * (q.y + 8 * q.z);
}
bool isClosed(int part, bool upper) { return (pass.walls >> (part * 2 + (upper ? 1 : 0)) & 1) != 0; }

// The node of an invocation: a workgroup a block, of 8^3.
bool listedNode(uvec3 group, uvec3 local, out ivec3 p, out int node) {
    uint place = group.y * 256u + group.x;
    p = ivec3(0);
    node = 0;
    if (place >= head[BlockCount]) return false;
    int b = int(blocks[blockTotal() + int(place)]);
    ivec3 across = blocksAcross();
    p = ivec3(b % across.x, b / across.x % across.y, b / (across.x * across.y)) * 8 + ivec3(local);
    node = int(place) * 512 + int(local.x) + 8 * (int(local.y) + 8 * int(local.z));
    return true;
}
bool listedGrain(uvec3 group, uint local, out uint i) {
    i = (group.y * 256u + group.x) * 256u + local;
    return i < head[GrainCount];
}

// One stream after the other: place; velocity, m / s; how that changes along the axes,
// 1 / s; the left strain (Cauchy-Green) less one: xx yy zz xy xz yz; what it went through; bits of its own.
const uint StreamPlace = 0u, StreamSpeed = 3u, StreamChange = 6u, StreamStrain = 15u, StreamPast = 21u, StreamSeed = 22u;
uint grainWord(uint i, uint stream) { return i + stream * uint(pass.size.w); }
vec3 grainThree(uint i, uint stream) { return vec3(grains[grainWord(i, stream)], grains[grainWord(i, stream + 1u)], grains[grainWord(i, stream + 2u)]); }
void putThree(uint i, uint stream, vec3 v) {
    grains[grainWord(i, stream)] = v.x;
    grains[grainWord(i, stream + 1u)] = v.y;
    grains[grainWord(i, stream + 2u)] = v.z;
}
mat3 changeOf(uint i) { return mat3(grainThree(i, StreamChange), grainThree(i, StreamChange + 3u), grainThree(i, StreamChange + 6u)); }

// Quadratic splines: the lowest of 3^3 nodes and what each counts along an axis.
ivec3 lowestNode(vec3 at) { return ivec3(floor(at - 0.5)); }
mat3 shares(vec3 at) { // column i: of the nodes i
    vec3 f = at - vec3(lowestNode(at));
    return mat3(0.5 * (1.5 - f) * (1.5 - f), 0.75 - (f - 1.0) * (f - 1.0), 0.5 * (f - 0.5) * (f - 0.5));
}
