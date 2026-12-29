// Shadow maps: one 2D array with reversed depth (1 at the light, 0 where nothing
// is), a layer per ShadowRecord. The points a filter looks at lie in the plane of
// the surface, each compared with its own depth: a flat surface never shadows
// itself, however wide the filter is.

layout(set = 0, binding = 5) uniform sampler2DArrayShadow shadowCompare;
layout(set = 0, binding = 6) uniform sampler2DArray shadowDepth;
layout(set = 0, binding = 10) uniform sampler2DArrayShadow domeCompare; // a layer per dome light
layout(set = 0, binding = 11) uniform sampler2DArray domeDepth;

const int FilterHard = 0;
const int FilterPcf = 1;
const int FilterPcss = 2;
const int ShadowTaps = 40;
const int BlockerTaps = 20;
const int DomeTaps = 6; // of each light, to find what is in the way and again for its edge

// Layer of a point light (the order of ShadowViews::add()).
int faceOf(vec3 d) {
    vec3 a = abs(d);
    if (a.x >= a.y && a.x >= a.z) return d.x >= 0.0 ? 0 : 1;
    if (a.y >= a.z) return d.y >= 0.0 ? 2 : 3;
    return d.z >= 0.0 ? 4 : 5;
}

struct ShadowPoint {
    vec3 at;       // uv of the array, reversed depth
    float layer;
    float distance; // from the light, metres along the view
    bool inside;
};

float shadowDistance(vec4 shape, float depth) {
    return shape.z > 0.0 ? shape.z * shape.w / (depth * (shape.w - shape.z) + shape.z) : (1.0 - depth) * shape.w;
}

ShadowPoint shadowPoint(int layer, vec3 world) {
    ShadowRecord view = shadowViews[layer];
    vec4 clip = view.viewProjection * vec4(world, 1.0);
    ShadowPoint p;
    p.inside = clip.w > 0.0;
    vec3 ndc = clip.xyz / max(clip.w, 1e-6);
    p.inside = p.inside && all(lessThan(abs(ndc.xy), vec2(1.0))) && ndc.z > 0.0;
    // A map may be smaller than the array: it fills the corner.
    float share = view.shape.x / float(textureSize(shadowDepth, 0).x);
    p.at = vec3((ndc.xy * 0.5 + 0.5) * share, ndc.z);
    p.layer = float(layer);
    p.distance = shadowDistance(view.shape, ndc.z);
    return p;
}

// 1 = lit. What no map covers is lit.
float shadowTap(int layer, vec3 world) {
    ShadowPoint p = shadowPoint(layer, world);
    return p.inside ? texture(shadowCompare, vec4(p.at.xy, p.layer, p.at.z)) : 1.0;
}

vec2 vogel(int index, int count, float turn) {
    float radius = sqrt((float(index) + 0.5) / float(count));
    float angle = float(index) * 2.39996323 + turn;
    return radius * vec2(cos(angle), sin(angle));
}

#ifndef FX_COMPUTE // the filter turns with the pixel
// Interleaved gradient noise: neighbours look elsewhere, the same pixel always at the
// same points.
float pixelTurn() {
    return 2.0 * Pi * fract(52.9829189 * fract(dot(gl_FragCoord.xy, vec2(0.06711056, 0.00583715))));
}

// How much of dome light `index` reaches `world`, as shadowOf(). Its rays are parallel:
// steps across it are steps on its map.
float domeOpen(int index, vec3 world, vec3 n, float turn) {
    ShadowRecord light = shadowViews[camera.display.z + index];
    float facing = max(dot(n, light.toLight.xyz), 0.05);
    vec3 origin = world + n * 1.5 * light.shape.y * (1.0 + 2.0 * (1.0 - facing));
    mat3 turned = mat3(light.viewProjection) * (0.5 * light.shape.w); // unit rows: across, along
    vec3 at = (light.viewProjection * vec4(origin, 1.0)).xyz;
    at.xy = at.xy * 0.5 + 0.5;
    vec3 tilt = turned * n;
    float metre = 1.0 / light.shape.w; // in uv and in depth
    vec2 slope = -tilt.xy / facing;    // depth to stay on the surface
    float reach = light.toLight.w * light.shape.w * 0.25;
    float gap = 0.0;
    float found = 0.0;
    turn += float(index) * 2.39996323;
    for (int i = 0; i < DomeTaps; ++i) {
        // Closer together towards the middle, where near things are found; what lies
        // outside of the cone of the light is not in its way.
        vec2 o = vogel(i, DomeTaps, turn);
        o *= length(o) * reach;
        float nearest = textureLod(domeDepth, vec3(at.xy + o * metre, float(index)), 0.0).r;
        float away = (nearest - at.z) * light.shape.w - dot(o, slope);
        if (away > 0.0 && length(o) <= away * light.toLight.w + light.shape.y) {
            gap += away;
            found += 1.0;
        }
    }
    if (found == 0.0) {
        return 1.0;
    }
    float radius = max(gap / found * light.toLight.w, light.shape.y);
    float open = 0.0;
    for (int i = 0; i < DomeTaps; ++i) {
        vec2 o = vogel(i, DomeTaps, turn + 1.0) * radius;
        open += texture(domeCompare, vec4(at.xy + o * metre, float(index), at.z + dot(o, slope) * metre));
    }
    return open / float(DomeTaps);
}

// How much of `light` reaches `world` on a surface with the geometric normal `n`
// (to the light's side); `toLight` is unit length.
float shadowOf(LightRecord light, vec3 world, vec3 n, vec3 toLight, float distanceToLight) {
    int first = int(light.shadow.x);
    if (first < 0) {
        return 1.0;
    }
    bool isPoint = int(light.position.w) == 1;
    bool isParallel = int(light.position.w) == 0;
    int layer = first + (isPoint ? faceOf(world - light.position.xyz) : 0);
    vec4 shape = shadowViews[layer].shape;
    float texel = shape.y * (isParallel ? 1.0 : distanceToLight);
    float facing = max(dot(n, toLight), 0.05);
    vec3 origin = world + n * light.shadow.z * texel * (1.0 + 2.0 * (1.0 - facing));
    int filterKind = int(light.shadow.y);
    if (filterKind == FilterHard || light.shadow.w <= 0.0) {
        return shadowTap(layer, origin);
    }
    vec3 across = normalize(cross(abs(toLight.y) < 0.9 ? vec3(0.0, 1.0, 0.0) : vec3(1.0, 0.0, 0.0), toLight));
    vec3 along = cross(toLight, across);
    float turn = pixelTurn();
    float radius = light.shadow.w;
    if (filterKind == FilterPcss) {
        float reach = isParallel ? radius * shape.w * 0.25 : radius;
        float sum = 0.0;
        float found = 0.0;
        for (int i = 0; i < BlockerTaps; ++i) {
            vec2 o = vogel(i, BlockerTaps, turn) * reach;
            vec3 offset = across * o.x + along * o.y;
            vec3 there = origin + offset - toLight * (dot(offset, n) / facing);
            ShadowPoint p = shadowPoint(first + (isPoint ? faceOf(there - light.position.xyz) : 0), there);
            float nearest = textureLod(shadowDepth, vec3(p.at.xy, p.layer), 0.0).r;
            if (p.inside && nearest > p.at.z) {
                sum += p.distance - shadowDistance(shape, nearest);
                found += 1.0;
            }
        }
        if (found == 0.0) {
            return 1.0;
        }
        float gap = max(sum / found, 0.0);
        radius *= isParallel ? gap : gap / max(distanceToLight - gap, 1e-3);
    }
    radius = max(radius, texel);
    float lit = 0.0;
    for (int i = 0; i < ShadowTaps; ++i) {
        vec2 o = vogel(i, ShadowTaps, turn) * radius;
        vec3 offset = across * o.x + along * o.y;
        vec3 there = origin + offset - toLight * (dot(offset, n) / facing);
        lit += shadowTap(first + (isPoint ? faceOf(there - light.position.xyz) : 0), there);
    }
    return lit / float(ShadowTaps);
}
#endif
