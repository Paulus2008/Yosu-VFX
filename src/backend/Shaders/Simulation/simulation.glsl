// The blocks of a simulation frame (Simulation/SimulationStep.h), set 0, and what
// both solvers do with them.

struct EmitterRecord {
    mat4 world;
    mat4 before;
    vec4 shape;
    vec4 direction;
    vec4 spread;
    vec4 life;
    ivec4 source;
    vec4 drag[16];
};
struct ForceRecord {
    vec4 position;
    vec4 direction;
    vec4 shape;
    ivec4 kind;
};
struct ColliderRecord {
    mat4 world;
    mat4 inverse;
    mat4 before;
    vec4 shape;
    vec4 surface;
    ivec4 kind;
};
struct SourceRecord {
    mat4 inverse;
    mat4 before;
    mat4 world;
    vec4 shape;
    vec4 amounts;
    vec4 velocity;
    ivec4 kind;
};
struct FieldRecord {
    vec4 origin;
    ivec4 size;
    ivec4 kind;
};

const int ColliderCard = 0;
const int ColliderField = 1;
const int ColliderFloor = 2;
const int ColliderDepth = 3;

layout(std430, set = 0, binding = 0) readonly buffer Emitters { EmitterRecord emitters[]; };
layout(std430, set = 0, binding = 1) readonly buffer Forces { ForceRecord forces[]; };
layout(std430, set = 0, binding = 2) readonly buffer Colliders { ColliderRecord colliders[]; };
layout(std430, set = 0, binding = 3) readonly buffer Sources { SourceRecord sources[]; };
layout(std430, set = 0, binding = 4) readonly buffer Fields { FieldRecord fields[]; };
layout(std430, set = 0, binding = 5) readonly buffer Triangles { vec4 triangles[]; };
layout(std430, set = 0, binding = 6) readonly buffer Distances { float distances[]; };

#include "Simulation/noise.glsl"
#include "Simulation/fields.glsl"

float fieldSample(FieldRecord field, ivec3 at) {
    ivec3 p = clamp(at, ivec3(0), field.size.xyz - 1);
    return distances[field.size.w + p.x + field.size.x * (p.y + field.size.y * p.z)];
}
// The distance to the surface of `field` from a point of its space, metres there.
float fieldAt(int index, vec3 point) {
    FieldRecord field = fields[index];
    vec3 local = (point - field.origin.xyz) / field.origin.w;
    vec3 inside = clamp(local, vec3(0.0), vec3(field.size.xyz - 1));
    ivec3 base = min(ivec3(inside), field.size.xyz - 2);
    vec3 t = inside - vec3(base);
    vec4 low = vec4(fieldSample(field, base), fieldSample(field, base + ivec3(1, 0, 0)),
                    fieldSample(field, base + ivec3(0, 1, 0)), fieldSample(field, base + ivec3(1, 1, 0)));
    vec4 high = vec4(fieldSample(field, base + ivec3(0, 0, 1)), fieldSample(field, base + ivec3(1, 0, 1)),
                     fieldSample(field, base + ivec3(0, 1, 1)), fieldSample(field, base + ivec3(1, 1, 1)));
    vec4 plane = mix(low, high, t.z);
    vec2 line = mix(plane.xy, plane.zw, t.y);
    return mix(line.x, line.y, t.x) + length(local - inside) * field.origin.w;
}
vec3 fieldNormal(int index, vec3 point) {
    float h = fields[index].origin.w;
    vec3 n = vec3(fieldAt(index, point + vec3(h, 0, 0)) - fieldAt(index, point - vec3(h, 0, 0)),
                  fieldAt(index, point + vec3(0, h, 0)) - fieldAt(index, point - vec3(0, h, 0)),
                  fieldAt(index, point + vec3(0, 0, h)) - fieldAt(index, point - vec3(0, 0, h)));
    return dot(n, n) > 1e-20 ? normalize(n) : vec3(0.0, 1.0, 0.0);
}
// How fast a collider is at a point of its space, world: with its matrix, and out of
// the shape it had a frame earlier.
vec3 motionOf(ColliderRecord c, vec3 local, float frame) {
    vec3 motion = ((c.world - c.before) * vec4(local, 1.0)).xyz;
    if (c.kind.x == ColliderField && c.kind.w >= 0) {
        motion += mat3(c.world) * fieldNormal(c.kind.z, local) * (fieldAt(c.kind.w, local) - fieldAt(c.kind.z, local));
    }
    return motion / frame;
}
float scaleOf(mat4 m) { return pow(max(abs(determinant(mat3(m))), 1e-18), 1.0 / 3.0); }

// What gravity, wind, turbulence, vortex, attractor, drag or a field do to something at
// `place`: `push` (m / s^2), and a flow that takes it along within 1 / `response`;
// `flow` is that response times the speed of the flow. Added to what is there.
void addForce(ForceRecord f, FieldPlace place, float drag, inout vec3 push, inout float response, inout vec3 flow) {
    vec3 p = place.position;
    vec3 v = place.velocity;
    vec3 off = p - f.position.xyz;
    float falloff = 1.0;
    if (f.position.w > 0.0 && f.kind.x != 0) {
        float r = clamp(1.0 - length(off) / f.position.w, 0.0, 1.0);
        falloff = r * r * (3.0 - 2.0 * r);
    }
    float strength = f.direction.w;
    float k = f.shape.x * falloff;
    if (f.kind.x == 0) {
        push += f.direction.xyz * strength;
    } else if (f.kind.x == 1) {
        response += k;
        flow += k * f.direction.xyz * strength;
    } else if (f.kind.x == 2) {
        response += k;
        flow += k * strength * turbulence(p, f.shape.y, place.time * f.shape.z, f.kind.y);
    } else if (f.kind.x == 3) { // round the axis; the pull keeps it on its circle
        vec3 arm = off - f.direction.xyz * dot(off, f.direction.xyz);
        float r = length(arm);
        if (r > 1e-5) {
            vec3 around = cross(f.direction.xyz, arm) / r;
            response += k;
            flow += k * (around * strength + f.direction.xyz * dot(v, f.direction.xyz));
            float speed = dot(v, around);
            push -= arm / r * min(speed * speed / r, 1.0e4) * falloff;
        }
    } else if (f.kind.x == 4) {
        float r = length(off);
        push -= r > 1e-5 ? off / r * strength * falloff : vec3(0.0);
    } else if (f.kind.x == 5) {
        response += max(strength, 0.0) * falloff * drag;
    } else if (f.kind.x == 9) { // air: the faster, the harder
        response += k * length(v) * drag;
    } else if (f.kind.x == 8) { // along Direction where it is no vector
        vec3 value = fieldValueAt(f.kind.z, place) * (isVectorField(f.kind.z) ? vec3(strength) : f.direction.xyz * strength);
        if (f.shape.x > 0.0) {
            response += k;
            flow += k * value;
        } else {
            push += falloff * value;
        }
    }
}
