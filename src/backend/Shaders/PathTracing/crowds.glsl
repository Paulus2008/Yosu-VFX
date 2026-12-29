// Particles on the way of a ray (particle_trace.comp): spheres, which are surfaces like any
// other, and discs that face where the ray comes from. Of soft ones as many rays end there
// as they are opaque; glowing ones let everything pass and send their light on top.

struct Crowd { // Scene3D/Render/PathScene.h: PathCrowd; the particles of a simulation
    mat4 model;
    float later; // seconds since the step that is drawn
    float scale;
    int particles; // their buffer among `meshes`
    int unused;
};
// Whether there may be particles or smoke. Made without them nothing of either is left in
// the program: a scene of meshes alone is traced in little more than half the time.
#ifdef FX_MATTER
const bool HasMatter = true;
#else
const bool HasMatter = false;
#endif
layout(std430, set = 3, binding = 1) readonly buffer Crowds { Crowd crowds[]; };

const uint InCrowd = 0x800000u; // Hit::draw: a particle; below it its crowd
const int LookSolid = 0;
const int LookGlow = 2;

bool isParticle(uint draw) { return HasMatter && (draw & InCrowd) != 0u; }
uvec4 particleWords(uint crowd, uint index, uint row) {
    int mesh = crowds[crowd].particles;
    uint at = index * 12u + row * 4u;
    return uvec4(wordOf(mesh, at), wordOf(mesh, at + 1u), wordOf(mesh, at + 2u), wordOf(mesh, at + 3u));
}
vec4 colorOfParticle(uvec4 words) { return vec4(unpackHalf2x16(words.x), unpackHalf2x16(words.y)); }
int kindOfParticle(uvec4 words) { return int(words.w & 0xFFu); }
vec4 ballOf(uint crowd, vec4 place, vec4 motion) { // world
    Crowd c = crowds[crowd];
    return vec4((c.model * vec4(place.xyz + motion.xyz * c.later, 1.0)).xyz, place.w * c.scale);
}

// Where a ray meets it, how much of it is there.
bool meetsParticle(uint crowd, uint index, vec3 eye, vec3 way, out int kind, out float t, out float alpha) {
    vec4 place = uintBitsToFloat(particleWords(crowd, index, 0u));
    vec4 motion = uintBitsToFloat(particleWords(crowd, index, 1u));
    uvec4 look = particleWords(crowd, index, 2u);
    vec4 ball = ballOf(crowd, place, motion);
    kind = kindOfParticle(look);
    vec3 off = ball.xyz - eye;
    t = dot(off, way);
    alpha = 1.0;
    vec3 beside_ = way * t - off;
    float square = dot(beside_, beside_) / (ball.w * ball.w);
    if (kind == LookSolid) {
        float half_ = ball.w * sqrt(max(1.0 - square, 0.0));
        t = t - half_ > 0.0 ? t - half_ : t + half_;
        return square < 1.0;
    }
    vec2 form = unpackHalf2x16(look.z); // streak, elongation
    alpha = unpackHalf2x16(look.y).y;
    if (form.x > 0.0 || form.y > 1.0) { // as scene3d_particle.vert
        vec3 right = normalize(cross(way, abs(way.y) < 0.99 ? vec3(0, 1, 0) : vec3(1, 0, 0)));
        vec3 up = cross(right, way);
        vec2 size = vec2(1.0);
        if (form.x <= 0.0) {
            vec3 turned_ = right * cos(motion.w) + up * sin(motion.w);
            up = up * cos(motion.w) - right * sin(motion.w);
            right = turned_;
            size.y = 1.0 / form.y;
        } else {
            vec3 along = mat3(crowds[crowd].model) * motion.xyz * form.x;
            along -= way * dot(along, way);
            float length_ = length(along);
            if (length_ > 1e-6) {
                right = along / length_;
                up = cross(right, way);
                size.x = 1.0 + 0.5 * length_ / ball.w;
                alpha /= size.x;
            }
        }
        vec2 corner = vec2(dot(beside_, right), dot(beside_, up)) / (ball.w * size);
        square = dot(corner, corner);
    }
    float edge = max(1.0 - square, 0.0);
    alpha = clamp(alpha * edge * edge, 0.0, 1.0);
    return alpha > 0.0;
}

Point pointOnParticle(Hit hit, vec3 eye, vec3 way) {
    uint crowd = hit.draw & (InCrowd - 1u);
    uvec4 look = particleWords(crowd, hit.triangle, 2u);
    vec4 ball = ballOf(crowd, uintBitsToFloat(particleWords(crowd, hit.triangle, 0u)), uintBitsToFloat(particleWords(crowd, hit.triangle, 1u)));
    bool solid = kindOfParticle(look) == LookSolid;
    vec3 color = max(colorOfParticle(look).rgb, 0.0);
    float own = solid ? float(look.w >> 8) / 65535.0 : 0.0;
    Point p;
    p.surface.position = eye + way * hit.t;
    p.surface.view = -way;
    vec3 outward = solid ? unit(p.surface.position - ball.xyz) : -way;
    p.front = dot(outward, way) < 0.0;
    p.facet = p.front ? outward : -outward;
    p.surface.normal = p.surface.geometric = p.facet;
    p.surface.position = solid ? ball.xyz + outward * ball.w : p.surface.position;
    p.surface.base = color * (1.0 - own);
    p.surface.emission = color * own;
    p.surface.metallic = 0.0;
    p.surface.roughness = 0.6;
    p.surface.alpha = 1.0;
    p.origin = p.surface.position;
    p.transmission = 0.0;
    p.ior = 1.5;
    p.opacity = 1.0;
    p.shading = solid ? ShadingPbr : ShadingUnlit;
    p.missing = false;
    p.water = false;
    return p;
}
