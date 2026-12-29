// Through the volumes of a render along a ray, all of them at once: where two overlap
// their smoke mixes. Included after volumes.glsl and shadow.glsl.

#include "Volumes/scattering.glsl"
#include "environment.glsl"

const int MostSteps = 4096; // through one volume

layout(set = 1, binding = 0) uniform sampler2D opaqueDistance; // of a deep picture
layout(set = 1, binding = 1) uniform sampler inGrid; // nothing beyond it
// Four for a volume: where the bricks of density, temperature, fuel and flame lie, those,
// where the bricks of the velocity lie, those. Metal has no open list of pictures with samplers.
layout(set = 1, binding = 2) uniform texture3D fields[];
#define FX_BRICK_SAMPLER inGrid
#include "Volumes/bricks.glsl"

ivec3 cellsOf(int field) { return textureSize(sampler3D(fields[nonuniformEXT(field)], inGrid), 0) * Brick; }
// A linear value of the bricks `field` + 1 with the table `field`, at 0..1 of the grid.
vec4 fieldAt(int field, vec3 uv) {
    if (any(lessThan(uv, vec3(0.0))) || any(greaterThan(uv, vec3(1.0)))) {
        return vec4(0.0);
    }
    ivec3 size = cellsOf(field);
    return mixedIn(fields[nonuniformEXT(field)], fields[nonuniformEXT(field + 1)], size, uv * vec3(size));
}
vec4 scalarsAt(int volume, vec3 uv) {
    if (volumes.items[volume].moved.w > 0.0) { // it came from there
        uv -= fieldAt(4 * volume + 2, uv).xyz * volumes.items[volume].moved.xyz;
    }
    return fieldAt(4 * volume, uv);
}
vec3 velocityAt(int volume, vec3 uv) { return fieldAt(4 * volume + 2, uv).xyz; }
vec3 uvOf(int volume, vec3 world) { return (volumes.items[volume].gridFromWorld * vec4(world, 1.0)).xyz; }

const int KeptSpans = 8; // of a ray; those of more volumes behind one tile are worked out again
struct Ray {
    vec3 eye;
    vec3 way;      // unit
    float forward; // view z a metre of it covers
    Range near;    // the volumes it may meet
    vec2 spans[KeptSpans]; // metres to the box of each, and out of it
    float from;    // of all of them
    float to;
    vec3 sky[SkyWays]; // what comes from there
};

vec2 spanAt(Ray ray, int n) { return n < KeptSpans ? ray.spans[n] : spanOf(entryOf(ray.near, n), ray.eye, ray.way); }
int mostPieces(Ray ray) { return ray.near.count * (MostSteps + 2); }

float stepOf(vec2 span, int volume) { return max(volumes.items[volume].grid.w, (span.y - span.x) / float(MostSteps)); }

Ray rayOf(vec2 pixel) {
    vec2 ndc = pixel * camera.size.zw * 2.0 - 1.0 - pass.jitter;
    vec4 far = volumes.worldFromClip * vec4(ndc, 0.5, 1.0);
    Ray ray;
    ray.eye = camera.position.xyz;
    ray.way = normalize(far.xyz / far.w - ray.eye);
    ray.forward = dot(vec3(camera.viewProjection[0][3], camera.viewProjection[1][3], camera.viewProjection[2][3]), ray.way);
    ray.from = 1e30;
    ray.to = 0.0;
    ray.near = Range(0, volumes.count.x, false);
    if (volumes.count.z >= 0) {
        ivec2 tile = tileOf(pixel);
        int at = volumes.count.z + 2 * (tile.y * Clusters.x + tile.x);
        ray.near = Range(int(lists[at]), int(lists[at + 1]), true);
    }
    float blurred = camera.counts.z != 0 ? log2(float(textureSize(environmentPicture, 0).x) / 8.0) : 0.0;
    for (int i = 0; i < SkyWays; ++i) {
        ray.sky[i] = camera.counts.z != 0 ? environmentAt(skyWay(i), max(blurred, 0.0)) : vec3(0.0);
    }
    for (int n = 0; n < ray.near.count; ++n) {
        vec2 span = spanOf(entryOf(ray.near, n), ray.eye, ray.way);
        if (n < KeptSpans) {
            ray.spans[n] = span;
        }
        if (span.y > span.x) {
            ray.from = min(ray.from, span.x);
            ray.to = max(ray.to, span.y);
        }
    }
    return ray;
}

// How far from `t` on a volume has nothing at all (metres), 0: it may have.
float emptyFrom(Ray ray, int volume, float t) {
    VolumeRecord v = volumes.items[volume];
    if (v.moved.w > 0.0) {
        return 0.0; // it is somewhere else than its bricks
    }
    vec3 at = (v.gridFromWorld * vec4(ray.eye + ray.way * t, 1.0)).xyz * v.grid.xyz;
    vec3 way = mat3(v.gridFromWorld) * ray.way * v.grid.xyz;
    way = mix(way, vec3(1e-6), lessThan(abs(way), vec3(1e-6)));
    ivec3 cell = clamp(ivec3(floor(at + sign(way) * 1e-3)), ivec3(0), ivec3(v.grid.xyz) - 1);
    return isSeen(fields[nonuniformEXT(4 * volume)], cell) ? 0.0 : pastBrick(at, way, 1.0 / way);
}
// The next piece of the ray from `t` on, in steps of the finest volume there; what lies
// between the boxes and between the bricks is passed over. The same pieces whoever asks. False: the end.
bool nextPiece(Ray ray, inout float t, out float end) {
    for (int tries = 0; tries <= ray.near.count; ++tries) {
        float nearest = 1e30; // border ahead
        float step_ = 1e30;
        for (int n = 0; n < ray.near.count; ++n) {
            int v = entryOf(ray.near, n);
            vec2 span = spanAt(ray, n);
            float least = 1e-4 * volumes.items[v].grid.w;
            if (span.y <= span.x || t >= span.y - least) {
                continue;
            }
            if (t >= span.x - least) {
                step_ = min(step_, max(stepOf(span, v), emptyFrom(ray, v, t)));
                nearest = min(nearest, span.y);
            } else {
                nearest = min(nearest, span.x);
            }
        }
        if (nearest >= 1e30) {
            return false;
        }
        if (step_ < 1e30) {
            end = min(t + step_, nearest);
            return true;
        }
        t = nearest;
    }
    return false;
}

// What a volume has at a point: absorption (1 / m), and what a metre of it sends.
void mediumAt(int volume, Ray ray, vec3 world, inout float absorbed, inout vec3 sent) {
    VolumeRecord v = volumes.items[volume];
    vec3 uv = (v.gridFromWorld * vec4(world, 1.0)).xyz;
    if (any(lessThan(uv, vec3(0.0))) || any(greaterThan(uv, vec3(1.0)))) {
        return;
    }
    vec4 value = scalarsAt(volume, uv);
    float here = value.x * v.smoke.w;
    if (isHoldout()) {
        absorbed += max(here, 0.0);
        return;
    }
    if (value.w > 0.0 && v.fire.x > 0.0) {
        sent += fireOf(value.y, v.fire.y, v.heatLight) * value.w * v.fire.x;
    }
    if (here <= 0.0) {
        return;
    }
    vec3 arriving = camera.ambient.rgb;
    Range near = lightsAt(world);
    for (int n = 0; n < near.count; ++n) {
        int i = entryOf(near, n);
        LightRecord l = lights[i];
        vec3 toLight = -l.direction.xyz;
        float away = 1e30;
        float falloff = 1.0;
        int kind = int(l.position.w);
        if (kind != 0) {
            vec3 d = l.position.xyz - world;
            float square = max(dot(d, d), 1e-4);
            away = sqrt(square);
            toLight = d / away;
            falloff = fadeOf(l, away) * falloffOf(l, toLight, square);
        }
        vec3 depth = -log(max(reachOf(volume, i, uv), 1e-6)) * v.shadow.rgb * v.fire.z;
        vec3 shown = scattered(v.scatter, depth, dot(toLight, ray.way));
        shown *= volumes.count.x > 1 ? shadowOfVolumes(i, world, toLight, away, volume) : vec3(1.0);
        int layer = int(l.shadow.x);
        if (layer >= 0) {
            shown *= shadowTap(layer + (kind == 1 ? faceOf(world - l.position.xyz) : 0), world);
        }
        arriving += l.color.rgb * falloff * shown;
    }
    if (camera.counts.x == 0 && camera.ambient.w > 0.5) {
        arriving += vec3(1.0); // headlight
    }
    if (camera.counts.z != 0) {
        vec3 sky = vec3(0.0);
        for (int i = 0; i < SkyWays; ++i) {
            sky += ray.sky[i] * scattered(v.scatter, -log(max(skyReachOf(volume, i, uv), 1e-6)) * v.shadow.rgb * v.fire.z, dot(skyWay(i), ray.way));
        }
        arriving += v.skySlices > 0 ? 0.5 / float(SkyWays) * sky : camera.environment.rgb * 0.5;
    }
    absorbed += here;
    sent += here * v.smoke.rgb * arriving;
}
// An even piece of `length_` metres, exactly.
void pass_(float absorbed, vec3 sent, float length_, inout vec3 light, inout float open) {
    float passes = exp(-absorbed * length_);
    light += open * sent * (absorbed * length_ > 1e-5 ? (1.0 - passes) / absorbed : length_);
    open *= passes;
}
void mediaAt(Ray ray, vec3 world, out float absorbed, out vec3 sent) {
    absorbed = 0.0;
    sent = vec3(0.0);
    for (int n = 0; n < ray.near.count; ++n) {
        mediumAt(entryOf(ray.near, n), ray, world, absorbed, sent);
    }
}
// Where in a piece it is looked at: another place for every pixel, no bands.
float turnOf(vec2 pixel) { return fract(52.9829189 * fract(dot(pixel, vec2(0.06711056, 0.00583715)))); }
