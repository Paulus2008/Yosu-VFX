// What the passes of a liquid share (RenderCore/Liquid/LiquidSolver.h). Places are
// counted in cells, speeds in m / s. Velocities lie on the lower faces of a cell,
// `level` (the distance to the surface in cells, negative inside) in its middle.
//
// Only blocks of 8^3 cells near the liquid are gone through. Particles write with whole
// numbers, so nothing depends on their order: the same steps give the same bits.

#include "simulation.glsl"

layout(std430, set = 0, binding = 7) buffer Particles { uint words[]; };
layout(std430, set = 0, binding = 8) buffer Head { uint head[]; };
layout(std430, set = 0, binding = 9) buffer Flow { float flow[]; };     // 3 a cell
layout(std430, set = 0, binding = 10) buffer Level { float level[]; };
layout(std430, set = 0, binding = 11) buffer Before { float before[]; }; // the flow before the forces
layout(std430, set = 0, binding = 12) buffer Work { int work[]; };       // 8 a cell
layout(std430, set = 0, binding = 13) buffer Solid { float solid[]; };   // at the corners of cells, in cells
layout(std430, set = 0, binding = 14) buffer Coefficients { float coefficient[]; }; // 4 a cell of every grid
layout(std430, set = 0, binding = 15) buffer Vectors { float vector[]; };
layout(std430, set = 0, binding = 16) buffer Blocks { uint blocks[]; };

#define SEA_BINDING 17
#define SEA_ACCESS readonly
#include "ocean.glsl"

layout(push_constant) uniform Pass {
    vec4 origin;  // of the grid; voxel
    ivec4 size;   // cells; room for so many particles
    ivec4 inner;  // cells within its walls: the rest only fills up blocks
    ivec4 range;  // first force, forces, first collider, colliders
    float dt;
    float time;   // seconds since the start
    float begun;  // where in the frame the step begins and ends
    float ended;
    float frame;  // seconds
    float band;   // cells below the surface with particles, 0 = everywhere
    int walls;    // closed sides, a bit each: -x +x -y +y -z +z; 64: the sea lies round it
    int number;   // by the pass
    float a[8];
} pass;

// Of `head`.
const int ParticleCount = 0;
const int Lost = 1;     // no room for them
const int Dead = 2;
const int Holes = 3;
const int Movers = 4;
const int BlockCount = 5;
const int Held = 6;     // a narrow band: particles there would be without it,
const int Poured = 7;   // and should be: what came less what left
const int RZ = 8;       // floats of the pressure
const int DQ = 9;
const int Alpha = 10;
const int Beta = 11;
const int RZ0 = 12;
const int Stopped = 13;
const int Rounds = 14;
const int Shrinking = 15; // float: share of the cells below the band
const int Deep = 16;      // number of those
const int LastStep = 17;  // float: seconds of the last part of a step
const int ParticleArguments = 24;
const int BlockArguments = 28;
const int HoleArguments = 32;
const int GridArguments = 36; // of the pressure, 4 a grid; none once it is done

const float Far = 1000.0;
const float MostCells = 7.5;         // a particle goes in a step: its block has neighbours
const float MomentumUnit = 1048576.0;
const float WeightUnit = 1048576.0;
const float LevelUnit = 65536.0;
const float ParticleRadius = 0.875;  // cells: no holes between them
const int Unknown = 1000;

int cellsOf(ivec3 size) { return size.x * size.y * size.z; }
int cells() { return cellsOf(pass.size.xyz); }
int cellAt(ivec3 p) { return p.x + pass.size.x * (p.y + pass.size.y * p.z); }
bool isInside(ivec3 p) { return all(greaterThanEqual(p, ivec3(0))) && all(lessThan(p, pass.inner.xyz)); }
int cornerAt(ivec3 p) {
    ivec3 q = clamp(p, ivec3(0), pass.size.xyz);
    return q.x + (pass.size.x + 1) * (q.y + (pass.size.y + 1) * q.z);
}
ivec3 axisOf(int part) { return ivec3(part == 0, part == 1, part == 2); }
bool isClosed(int part, bool upper) { return (pass.walls >> (part * 2 + (upper ? 1 : 0)) & 1) != 0; }

#include "matter.glsl"

// The sea round the liquid: what flows through its closed sides, and what it is near them.
const float SeaRim = 3.0; // cells that are only sea
bool hasSea() { return (pass.walls & 64) != 0; }
float fromSides(vec3 at) { // cells; the floor is one of them
    vec2 d = min(at.xz, vec2(pass.inner.xz) - at.xz);
    return min(min(d.x, d.y), at.y);
}
// 1 at the sides, 0 where the liquid alone goes on.
float seaShare(vec3 at) {
    if (at.y < SeaRim) return 1.0;
    float whole = max(sea[SeaBlend] / pass.origin.w, SeaRim + 1.0);
    vec2 d = min(at.xz, vec2(pass.inner.xz) - at.xz);
    float t = clamp((min(d.x, d.y) - SeaRim) / (whole - SeaRim), 0.0, 1.0);
    return (1.0 - t) * (1.0 - t);
}
vec3 seaSpeedAt(vec3 at) {
    vec3 world = worldOf(at);
    return seaSpeed(seaOver(world.xz, pass.origin.w), world.y);
}

float headFloat(int at) { return uintBitsToFloat(head[at]); }
void putHead(int at, float value) { head[at] = floatBitsToUint(value); }

ivec3 blocksAcross() { return pass.size.xyz / 8; }
int blockTotal() { return cellsOf(blocksAcross()); }
int blockAt(ivec3 b) { return b.x + blocksAcross().x * (b.y + blocksAcross().y * b.z); }
// Parts of `blocks`: the list, marks, numbers to add up (8 a block), sums of those,
// parts of dot products (8 a block), sums of these.
int marksAt() { return blockTotal(); }
int countsAt() { return 2 * blockTotal(); }
int sumsAt() { return 10 * blockTotal(); }
int partsAt() { return 11 * blockTotal() + 16; }

// The cell of an invocation: workgroups of 4^3, 8 a block of the list, 64 blocks a row.
bool listedCell(uvec3 group, uvec3 local, out ivec3 p, out uint part) {
    part = group.y * 512u + group.x;
    if ((part >> 3) >= head[BlockCount]) {
        p = ivec3(0);
        return false;
    }
    int b = int(blocks[part >> 3]);
    ivec3 across = blocksAcross();
    ivec3 block = ivec3(b % across.x, b / across.x % across.y, b / (across.x * across.y));
    ivec3 sub = ivec3(part & 1u, (part >> 1) & 1u, (part >> 2) & 1u);
    p = block * 8 + sub * 4 + ivec3(local);
    return true;
}

// --- particles ----------------------------------------------------------------------

// Eleven words, one stream after the other: place, velocity, and nine halves: how the
// velocity changes from cell to cell round it.
const uint ParticleWords = 11u;
const float Gone = -1e30;

vec3 placeOf(uint i) {
    uint room = uint(pass.size.w);
    return uintBitsToFloat(uvec3(words[i], words[i + room], words[i + 2u * room]));
}
void putPlace(uint i, vec3 v) {
    uint room = uint(pass.size.w);
    uvec3 bits = floatBitsToUint(v);
    words[i] = bits.x;
    words[i + room] = bits.y;
    words[i + 2u * room] = bits.z;
}
vec3 speedOf(uint i) {
    uint room = uint(pass.size.w);
    return uintBitsToFloat(uvec3(words[i + 3u * room], words[i + 4u * room], words[i + 5u * room]));
}
void putSpeed(uint i, vec3 v) {
    uint room = uint(pass.size.w);
    uvec3 bits = floatBitsToUint(v);
    words[i + 3u * room] = bits.x;
    words[i + 4u * room] = bits.y;
    words[i + 5u * room] = bits.z;
}
// Column i: the change of the parts of the velocity along axis i.
mat3 affineOf(uint i) {
    uint room = uint(pass.size.w);
    vec2 h[5];
    for (uint k = 0u; k < 5u; ++k) {
        h[k] = unpackHalf2x16(words[i + (6u + k) * room]);
    }
    return mat3(h[0].x, h[0].y, h[1].x, h[1].y, h[2].x, h[2].y, h[3].x, h[3].y, h[4].x);
}
void putAffine(uint i, mat3 c) {
    uint room = uint(pass.size.w);
    c = mat3(clamp(c[0], -6e4, 6e4), clamp(c[1], -6e4, 6e4), clamp(c[2], -6e4, 6e4));
    words[i + 6u * room] = packHalf2x16(vec2(c[0].x, c[0].y));
    words[i + 7u * room] = packHalf2x16(vec2(c[0].z, c[1].x));
    words[i + 8u * room] = packHalf2x16(vec2(c[1].y, c[1].z));
    words[i + 9u * room] = packHalf2x16(vec2(c[2].x, c[2].y));
    words[i + 10u * room] = packHalf2x16(vec2(c[2].z, 0.0));
}
// The particle of an invocation (256 a workgroup, 256 of these a row).
bool listedParticle(uvec3 group, uint local, out uint i) {
    i = (group.y * 256u + group.x) * 256u + local;
    return i < head[ParticleCount];
}
void addParticle(vec3 at, vec3 velocity, mat3 affine) {
    uint i = atomicAdd(head[ParticleCount], 1u);
    if (i >= uint(pass.size.w)) {
        atomicAdd(head[Lost], 1u); // the pass after takes the count back
        return;
    }
    putPlace(i, at);
    putSpeed(i, velocity);
    putAffine(i, affine);
}

// --- fields ---------------------------------------------------------------------------

float levelAt(ivec3 p) { return level[cellAt(clamp(p, ivec3(0), pass.inner.xyz - 1))]; }
// The eight values round a place and how much each counts.
#define TRILINEAR(result, VALUE, at)                                                                      \
    {                                                                                                     \
        ivec3 base_ = ivec3(floor(at));                                                                   \
        vec3 t_ = (at) - vec3(base_);                                                                     \
        result = mix(mix(mix(VALUE(base_), VALUE(base_ + ivec3(1, 0, 0)), t_.x),                          \
                         mix(VALUE(base_ + ivec3(0, 1, 0)), VALUE(base_ + ivec3(1, 1, 0)), t_.x), t_.y),  \
                     mix(mix(VALUE(base_ + ivec3(0, 0, 1)), VALUE(base_ + ivec3(1, 0, 1)), t_.x),         \
                         mix(VALUE(base_ + ivec3(0, 1, 1)), VALUE(base_ + ivec3(1, 1, 1)), t_.x), t_.y), t_.z); \
    }
float levelOf(vec3 at) {
    float value;
    TRILINEAR(value, levelAt, at - 0.5)
    return value;
}
float cornerValue(ivec3 p) { return solid[cornerAt(p)]; }
float solidOf(vec3 at) {
    float value;
    TRILINEAR(value, cornerValue, at)
    return value;
}
vec3 solidNormal(vec3 at) {
    const float H = 0.5;
    vec3 n = vec3(solidOf(at + vec3(H, 0, 0)) - solidOf(at - vec3(H, 0, 0)), solidOf(at + vec3(0, H, 0)) - solidOf(at - vec3(0, H, 0)),
                  solidOf(at + vec3(0, 0, H)) - solidOf(at - vec3(0, 0, H)));
    float l = length(n);
    return l > 1e-6 ? n / l : vec3(0.0, 1.0, 0.0);
}

// The part of a square that is outside of solids, by the distances at its corners.
float openEdge(float a, float b) { return a > 0.0 ? (b > 0.0 ? 1.0 : a / (a - b)) : (b > 0.0 ? b / (b - a) : 0.0); }
float openSquare(float a, float b, float c, float d) { // round it
    int out_ = int(a > 0.0) + int(b > 0.0) + int(c > 0.0) + int(d > 0.0);
    if (out_ == 4) return 1.0;
    if (out_ == 0) return 0.0;
    // Turned until `a` is the first one outside after one inside.
    for (int i = 0; i < 4 && !(a > 0.0 && d <= 0.0); ++i) {
        float first = a;
        a = b;
        b = c;
        c = d;
        d = first;
    }
    if (out_ == 1) return 0.5 * openEdge(a, b) * openEdge(a, d);
    if (out_ == 3) return 1.0 - 0.5 * (1.0 - openEdge(c, d)) * (1.0 - openEdge(a, d));
    if (b > 0.0) return 0.5 * (openEdge(a, d) + openEdge(b, c));
    return 0.5 * (openEdge(a, b) * openEdge(a, d) + openEdge(c, b) * openEdge(c, d));
}
// How far the lower face `part` of a cell lets the liquid through; also of the cells just
// outside the upper sides.
float openness(int part, ivec3 p) {
    if (p[part] <= 0) return isClosed(part, false) ? 0.0 : 1.0;
    if (p[part] >= pass.inner[part]) return isClosed(part, true) ? 0.0 : 1.0;
    if (pass.range.w == 0) return 1.0;
    ivec3 u = axisOf((part + 1) % 3);
    ivec3 v = axisOf((part + 2) % 3);
    float open = openSquare(cornerValue(p), cornerValue(p + u), cornerValue(p + u + v), cornerValue(p + v));
    return open < 0.05 ? 0.0 : open;
}

// A part of a velocity field; outside of the grid that of the last faces, and through a
// closed side what the sea does there, or nothing.
float sideSpeed(int part, ivec3 p) {
    if (!hasSea() || (part == 1 && p.y > 0)) return 0.0;
    p = clamp(p, ivec3(0), pass.inner.xyz);
    vec3 at = vec3(p) + 0.5;
    at[part] = float(p[part]);
    return seaSpeedAt(at)[part];
}
float flowFace(int part, ivec3 p) {
    if ((p[part] <= 0 && isClosed(part, false)) || (p[part] >= pass.inner[part] && isClosed(part, true))) return sideSpeed(part, p);
    return flow[cellAt(clamp(p, ivec3(0), pass.inner.xyz - 1)) + part * cells()];
}
float beforeFace(int part, ivec3 p) {
    if ((p[part] <= 0 && isClosed(part, false)) || (p[part] >= pass.inner[part] && isClosed(part, true))) return sideSpeed(part, p);
    return before[cellAt(clamp(p, ivec3(0), pass.inner.xyz - 1)) + part * cells()];
}
vec3 faceShift(int part) { return vec3(0.5) - 0.5 * vec3(axisOf(part)); }
float flowPart(int part, vec3 at) {
    vec3 q = at - faceShift(part);
    ivec3 b = ivec3(floor(q));
    vec3 t = q - vec3(b);
    vec4 low = vec4(flowFace(part, b), flowFace(part, b + ivec3(1, 0, 0)), flowFace(part, b + ivec3(0, 1, 0)), flowFace(part, b + ivec3(1, 1, 0)));
    vec4 high = vec4(flowFace(part, b + ivec3(0, 0, 1)), flowFace(part, b + ivec3(1, 0, 1)), flowFace(part, b + ivec3(0, 1, 1)), flowFace(part, b + ivec3(1, 1, 1)));
    vec4 plane = mix(low, high, t.z);
    vec2 line = mix(plane.xy, plane.zw, t.y);
    return mix(line.x, line.y, t.x);
}
vec3 flowOf(vec3 at) { return vec3(flowPart(0, at), flowPart(1, at), flowPart(2, at)); }
// The flow at a place, how it changes there from cell to cell, and what it was before.
void gatherFlow(vec3 at, out vec3 now, out vec3 then, out mat3 change) {
    now = then = vec3(0.0);
    change = mat3(0.0);
    for (int part = 0; part < 3; ++part) {
        vec3 q = at - faceShift(part);
        ivec3 b = ivec3(floor(q));
        vec3 t = q - vec3(b);
        for (int i = 0; i < 8; ++i) {
            ivec3 o = ivec3(i & 1, (i >> 1) & 1, i >> 2);
            vec3 w = mix(1.0 - t, t, vec3(o));
            vec3 s = vec3(o) * 2.0 - 1.0;
            float v = flowFace(part, b + o);
            now[part] += w.x * w.y * w.z * v;
            then[part] += w.x * w.y * w.z * beforeFace(part, b + o);
            change[0][part] += s.x * w.y * w.z * v;
            change[1][part] += w.x * s.y * w.z * v;
            change[2][part] += w.x * w.y * s.z * v;
        }
    }
}

vec3 solidSpeed(vec3 at) {
    vec3 velocity;
    float friction;
    nearestCollider(worldOf(at), velocity, friction);
    return velocity;
}
float sourceDistance(EmitterRecord e, vec3 at, out vec3 local) {
    if (int(e.shape.w) == 4) { // the sea, at first everywhere, then at the sides
        vec3 world = worldOf(at);
        local = (inverse(e.world) * vec4(world, 1.0)).xyz;
        float rim = e.direction.w > 0.5 ? -Far : fromSides(at) - SeaRim;
        return rim > 1.0 ? rim : max((world.y - seaHeight(world.xz, pass.origin.w)) / pass.origin.w, rim);
    }
    return shapeDistance(e, at, local);
}
vec3 sourceSpeed(EmitterRecord e, vec3 local) {
    if (int(e.shape.w) == 4) return seaSpeedAt(((e.world * vec4(local, 1.0)).xyz - pass.origin.xyz) / pass.origin.w);
    return shapeSpeed(e, local);
}
bool isLiquid(ivec3 p) { return isInside(p) && level[cellAt(p)] < 0.0; }
// The share of the way from a cell with liquid to one without that is liquid.
float shareWet(float wet, float dry) { return clamp(wet / (wet - dry), 0.05, 1.0); }
