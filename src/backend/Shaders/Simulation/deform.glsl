// Cloth, ropes and soft bodies (Simulation/Deformable/DeformableModel.h) as they are solved:
// extended position based dynamics in small parts of a frame (Macklin et al. 2019).

#include "Simulation/simulation.glsl"

struct PointRecord {
    vec4 rest;   // 1 / mass
    vec4 body;   // thickness, radius against others, length of the tether, push of the air
    ivec4 links; // pin, first of faces, faces, object
    int anchor;
    float friction;
    float damping;
    float area;  // of a rope across the wind; of cloth: how its tether gives, m / N
};
struct RodRecord {
    vec4 turn;
    vec4 body;   // 1 / inertia, length, damping, share of the force it tears at
    ivec4 links; // pin, object, points
};
struct ConstraintRecord {
    ivec4 at;
    vec4 a;
    vec4 b;
    vec4 c;
};
struct PinRecord { // Simulation/SimulationStep.h
    mat4 before; // from where a point starts to where it is held, a frame earlier
    mat4 now;
    vec4 turnBefore;
    vec4 turnNow;
    ivec4 kind;  // PinOff ...; whose body, from 1 on; how many points hold it
};
struct BodyRecord { // Simulation/SimulationStep.h
    vec4 centre; // of its mass; 1 / mass
    vec4 travel; // of that in the frame; x what it feels
    vec4 spin;   // the same of its turn
    vec4 turnBefore;
    vec4 turnNow;
    mat3 inertia; // 1 / that
    ivec4 key;
};
const int PinOff = 0;
const int PinFixed = 1; // whatever pulls at it
const int PinBody = 2;  // a rigid one, which feels it

layout(std430, set = 0, binding = 7) buffer State { vec4 state[]; };
layout(std430, set = 0, binding = 8) buffer Scratch { vec4 scratch[]; };
layout(std430, set = 0, binding = 9) buffer Cells { uint cells[]; }; // heads of lists, then the next of each point
layout(std430, set = 0, binding = 10) readonly buffer Points { PointRecord points[]; };
layout(std430, set = 0, binding = 11) readonly buffer Constraints { ConstraintRecord constraints[]; };
layout(std430, set = 0, binding = 12) readonly buffer Faces { ivec2 faces[]; };
layout(std430, set = 0, binding = 13) readonly buffer Rods { RodRecord rods[]; };
layout(std430, set = 0, binding = 14) readonly buffer Pins { PinRecord pins[]; };
layout(std430, set = 0, binding = 15) buffer Felt { uint felt[]; }; // 64 a body, see below
layout(std430, set = 0, binding = 16) readonly buffer Bodies { BodyRecord bodies[]; };

layout(push_constant) uniform Pass {
    vec4 origin;  // of the world: matter.glsl
    ivec4 range;  // field of a wind or -1, bodies, first collider, colliders
    float ended;  // where in the frame this part ends
    float frame;  // seconds
    float h;      // of the part
    float time;
    int first;    // of a batch; else which part it is
    int count;
    uint points;
    uint rods;
    vec4 gravity; // edge of a cell of the search
    vec4 wind;    // share of gusts
    float gust;   // their size
    uint buckets; // a power of two
    float unit;   // of a momentum as a whole number
    float mass;   // of all
} pass;

#include "Simulation/matter.glsl"

// Of `state`.
uint speedRow(uint i) { return pass.points + i; }
uint turnRow(uint i) { return 2u * pass.points + i; }
uint spinRow(uint i) { return 2u * pass.points + pass.rods + i; } // w: how hard it is pulled, N; below 0: torn
// Of `scratch`: where a point was before this part, what pushes it, the air round it; how a rod
// was turned, what is known of it on the way along its rope; where a point would get to alone.
uint shiftRow(uint i) { return pass.points + i; }
uint airRow(uint i) { return 2u * pass.points + i; }
uint turnedRow(uint i) { return 3u * pass.points + i; }
uint sweptRow(uint i) { return 3u * pass.points + pass.rods + i; }
uint aloneRow(uint i) { return 3u * pass.points + 2u * pass.rods + i; }

vec4 times(vec4 a, vec4 b) { return vec4(a.w * b.xyz + b.w * a.xyz + cross(a.xyz, b.xyz), a.w * b.w - dot(a.xyz, b.xyz)); }
vec4 conjugate(vec4 q) { return vec4(-q.xyz, q.w); }

// Of `felt`: a body gives way within the frame, else light ones on stiff cloth would swing up.
// What RigidWorld worked out for it, with what it felt in the frame before, is only the way
// it would go; it leaves that by what it feels now, and RigidWorld gets the difference.
const uint BodyWords = 64u;
const uint Blow = 0u;     // whole numbers of this part: momentum, turning momentum, mass that touches it
const uint Touching = 6u;
const uint Force = 8u;    // mean of the frame, torque
const uint Off = 14u;     // from its way: place, speed, turn, spin
const uint Start = 26u;   // when the frame began: place and turn it was off, then speed and spin x the frame
const uint Assumed = 38u; // the force and torque that are in its way already
const uint Touched = 44u; // mass that touched it in the part before
const uint Known = 45u;   // key
const uint Place = 48u;   // where it was in the end, how it was turned (4), speed, spin
uint bodyRow(int body, uint what) { return uint(body) * BodyWords + what; }
vec3 feltAt(int body, uint what) { uint at = bodyRow(body, what); return vec3(uintBitsToFloat(felt[at]), uintBitsToFloat(felt[at + 1u]), uintBitsToFloat(felt[at + 2u])); }
void setFelt(int body, uint what, vec3 v) {
    uint at = bodyRow(body, what);
    for (uint k = 0u; k < 3u; ++k) felt[at + k] = floatBitsToUint(v[k]);
}
vec3 centreOf(int body) { return bodies[body].centre.xyz - bodies[body].travel.xyz * (1.0 - pass.ended); }
// It goes on where it was and as fast as it was, and gets to the end of its way as if one force
// had pulled it there: a jump of the speed at every frame would swing up what is stiff.
vec3 bow(vec3 off, vec3 faster) { return (1.0 - pass.ended) * (off * (1.0 + pass.ended) + faster * pass.ended); }
vec3 bowSpeed(vec3 off, vec3 faster) { return (faster * (1.0 - 2.0 * pass.ended) - off * 2.0 * pass.ended) / pass.frame; }
vec3 offAngle(int body) { return bow(feltAt(body, Start + 3u), feltAt(body, Start + 9u)) + feltAt(body, Off + 6u) + feltAt(body, Off + 9u) * pass.h; }
// How far a place of a body is off its way at the end of this part; `speed`: of that.
vec3 offOf(int body, vec3 where, out vec3 speed) {
    vec3 arm = where - centreOf(body);
    vec3 from = feltAt(body, Start);
    vec3 faster = feltAt(body, Start + 6u);
    vec3 goes = feltAt(body, Off + 3u);
    speed = goes + bowSpeed(from, faster) + cross(feltAt(body, Off + 9u) + bowSpeed(feltAt(body, Start + 3u), feltAt(body, Start + 9u)), arm);
    return bow(from, faster) + feltAt(body, Off) + goes * pass.h + cross(offAngle(body), arm);
}
vec4 offTurn(int body) { return normalize(vec4(0.5 * offAngle(body), 1.0)); }

vec3 heldAt(PinRecord pin, vec3 rest) {
    vec3 at = mix((pin.before * vec4(rest, 1.0)).xyz, (pin.now * vec4(rest, 1.0)).xyz, pass.ended);
    vec3 speed;
    return pin.kind.x == PinBody ? at + offOf(pin.kind.y - 1, at, speed) : at;
}

uint cellOf(ivec3 cell) {
    uvec3 c = uvec3(cell) * uvec3(73856093u, 19349663u, 83492791u);
    uint h = c.x ^ c.y ^ c.z;
    return (h ^ (h >> 15)) & (pass.buckets - 1u);
}
const float Fastest = 300.0; // m / s
const float MassUnit = 1073741824.0; // of all of them
