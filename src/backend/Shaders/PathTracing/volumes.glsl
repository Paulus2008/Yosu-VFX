// Smoke and fire on the way of a path (Scene3D/Render/PathScene.h: PathVolume). Where it
// next meets smoke is found by chance, as often as there is smoke: tentative places as
// dense as the densest cell of each brick, of which as many count as are smoke (delta
// tracking). What gets through to a light is estimated the same way (ratio tracking).
// Neither depends on the size of a step, so there are no steps to be seen.

#include "Volumes/scattering.glsl"

struct PathVolume {
    mat4 cellsFromWorld;
    vec4 smoke;   // rgb, extinction of density 1 (1 / m)
    vec4 fire;    // strength, kelvin at temperature 1, shadows on itself, brightness by heat
    vec4 shadow;  // how much of each colour they take, shadows on the rest
    vec4 scatter; // Volumes/scattering.glsl
    vec4 moved;   // cells by a metre a second since the step that is drawn, w: 0 = nothing
    ivec4 size;   // cells; the first of its fields
    ivec4 low;    // the box round what it holds, bricks: written by the GPU
    ivec4 high;
};
layout(std430, set = 3, binding = 0) readonly buffer PathVolumes { PathVolume volumes[]; };
layout(set = 3, binding = 2) uniform sampler inGrid;
// Five for a volume: where its bricks lie, those, the same of the velocity, and the most
// there is in each brick (volume_most.comp).
layout(set = 3, binding = 3) uniform texture3D fields[];
#define FX_BRICK_SAMPLER inGrid
#include "Volumes/bricks.glsl"

const int MostTries = 16384; // in one volume; more than any ray needs

uint whiteState;
void startWhite() { whiteState = hashOf(randomSeed ^ hashOf(randomIndex * 0x9e3779b9u + ++randomPair)); }
float white() { // plain chance, for how often nobody knows
    whiteState = whiteState * 747796405u + 2891336453u;
    return shareOf(hashOf(whiteState));
}

struct Crossing { // of a volume, cells and metres
    vec3 from;
    vec3 way;
    vec3 inv;
    float t;
    float end;
};
bool crosses(PathVolume v, vec3 eye, vec3 way, float far, out Crossing c) {
    c.from = (v.cellsFromWorld * vec4(eye, 1.0)).xyz;
    c.way = mat3(v.cellsFromWorld) * way;
    c.way = mix(c.way, vec3(1e-6), lessThan(abs(c.way), vec3(1e-6)));
    c.inv = 1.0 / c.way;
    vec3 a = (vec3(v.low.xyz * Brick) - c.from) * c.inv;
    vec3 b = (vec3(v.high.xyz * Brick) - c.from) * c.inv;
    vec3 near = min(a, b);
    vec3 last = max(a, b);
    c.t = max(max(near.x, max(near.y, near.z)), 0.0);
    c.end = min(min(last.x, min(last.y, last.z)), far);
    return all(lessThan(v.low.xyz, v.high.xyz)) && c.t < c.end;
}
// The brick the way is in, what may be in it, and where it leaves it.
vec2 mostAt(PathVolume v, Crossing c, out float leaves) {
    vec3 at = c.from + c.way * c.t;
    ivec3 brick = clamp(ivec3(floor((at + sign(c.way) * 1e-3) / float(Brick))), ivec3(0), v.size.xyz / Brick - 1);
    leaves = min(c.t + pastBrick(at, c.way, c.inv), c.end);
    return texelFetch(sampler3D(fields[nonuniformEXT(v.size.w + 4)], inGrid), brick, 0).xy;
}
vec4 matterAt(PathVolume v, vec3 at) {
    if (v.moved.w > 0.0) { // it came from there
        ivec3 cells = textureSize(sampler3D(fields[nonuniformEXT(v.size.w + 2)], inGrid), 0) * Brick;
        at -= mixedIn(fields[nonuniformEXT(v.size.w + 2)], fields[nonuniformEXT(v.size.w + 3)], cells, at * vec3(cells) / vec3(v.size.xyz)).xyz * v.moved.xyz;
        if (any(lessThan(at, vec3(0.0))) || any(greaterThan(at, vec3(v.size.xyz)))) {
            return vec4(0.0);
        }
    }
    return mixedIn(fields[nonuniformEXT(v.size.w)], fields[nonuniformEXT(v.size.w + 1)], v.size.xyz, at);
}

// The volume a path meets first before `far`, which is then where; -1: none.
int metSmoke(vec3 eye, vec3 way, inout float far) {
    int met = -1;
    startWhite();
    for (int i = 0; i < path.sky.w; ++i) {
        PathVolume v = volumes[i];
        Crossing c;
        if (!crosses(v, eye, way, far, c)) {
            continue;
        }
        float left = -log(1.0 - white()); // optical depth to the next try
        for (int n = 0; n < MostTries && c.t < c.end; ++n) {
            float leaves;
            float most = mostAt(v, c, leaves).x * v.smoke.w;
            float ahead = left > most * (leaves - c.t) ? 1e30 : left / most;
            if (ahead >= leaves - c.t) {
                left -= most * (leaves - c.t);
                c.t = leaves;
                continue;
            }
            c.t += ahead;
            if (white() * most < matterAt(v, c.from + c.way * c.t).x * v.smoke.w) {
                far = c.t;
                met = i;
                break;
            }
            left = -log(1.0 - white());
        }
    }
    return met;
}

// What fire sends into a way up to `far`; it burns where there is no smoke too.
vec3 fireAlong(vec3 eye, vec3 way, float far) {
    vec3 sum = vec3(0.0);
    startWhite();
    for (int i = 0; i < path.sky.w; ++i) {
        PathVolume v = volumes[i];
        Crossing c;
        if (v.fire.x <= 0.0 || !crosses(v, eye, way, far, c)) {
            continue;
        }
        float cell = 1.0 / length(c.way);
        for (int n = 0; n < MostTries && c.t < c.end; ++n) {
            float leaves;
            if (mostAt(v, c, leaves).y <= 0.0) {
                c.t = leaves;
                continue;
            }
            float ahead = min(2.0 * cell, leaves - c.t); // anywhere within: right on average
            vec4 value = matterAt(v, c.from + c.way * (c.t + ahead * white()));
            sum += value.w > 0.0 ? fireOf(value.y, v.fire.y, v.fire.w) * (value.w * v.fire.x * ahead) : vec3(0.0);
            c.t += ahead;
        }
    }
    return sum;
}

int lightIn = -1; // the volume light is looked for from

// What smoke leaves of light on its way to a point.
vec3 throughSmoke(vec3 eye, vec3 way, float far) {
    vec3 open = vec3(1.0);
    startWhite();
    for (int i = 0; i < path.sky.w; ++i) {
        PathVolume v = volumes[i];
        vec3 takes = v.shadow.rgb * (i == lightIn ? v.fire.z : v.shadow.w) * v.smoke.w;
        float strongest = max(takes.r, max(takes.g, takes.b));
        Crossing c;
        if (strongest <= 0.0 || !crosses(v, eye, way, far, c)) {
            continue;
        }
        float left = -log(1.0 - white());
        for (int n = 0; n < MostTries && c.t < c.end; ++n) {
            float leaves;
            float most = mostAt(v, c, leaves).x * strongest;
            float ahead = left > most * (leaves - c.t) ? 1e30 : left / most;
            if (ahead >= leaves - c.t) {
                left -= most * (leaves - c.t);
                c.t = leaves;
                continue;
            }
            c.t += ahead;
            open *= max(1.0 - takes / most * matterAt(v, c.from + c.way * c.t).x, 0.0);
            float still = max(open.r, max(open.g, open.b));
            if (still < 0.05) { // seldom worth the rest
                if (white() >= still * 20.0) {
                    return vec3(0.0);
                }
                open /= still * 20.0;
            }
            left = -log(1.0 - white());
        }
    }
    return open;
}

// Where light goes on in smoke, and how likely it does.
float turnPdf(vec4 scatter, float cosine) { return phaseOf(scatter, 1.0, cosine) / (4.0 * Pi); }
vec3 turned(vec4 scatter, vec3 way, out float pdf) {
    vec2 r = random2();
    bool back = r.x < scatter.w;
    r.x = back ? r.x / scatter.w : (r.x - scatter.w) / (1.0 - scatter.w);
    float g = back ? -scatter.z : scatter.y;
    float cosine = 1.0 - 2.0 * r.x;
    if (abs(g) > 1e-3) {
        float s = (1.0 - g * g) / (1.0 - g + 2.0 * g * r.x);
        cosine = clamp((1.0 + g * g - s * s) / (2.0 * g), -1.0, 1.0);
    }
    float sine = sqrt(max(1.0 - cosine * cosine, 0.0));
    pdf = turnPdf(scatter, cosine);
    return frameOf(way) * vec3(sine * cos(2.0 * Pi * r.y), sine * sin(2.0 * Pi * r.y), cosine);
}
