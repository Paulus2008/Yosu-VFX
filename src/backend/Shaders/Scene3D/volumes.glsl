// The volumes of a render (RenderCore/Simulation/SimulationPainter.h), set 0: where they
// are, and how much light and sight they let through. Included after lists.glsl.

const int LightsASlab = 4; // SimulationSolver::LightsASlab

struct VolumeRecord {
    mat4 gridFromWorld; // 0..1 over the grid
    mat4 model;         // simulation to world
    mat4 nextModel;     // a frame later
    vec4 grid;          // cells, metres of one in the world
    vec4 smoke;         // rgb, absorption of density 1 (1 / m)
    vec4 fire;          // strength, kelvin at temperature 1, shadows on itself, seconds a frame
    vec4 shadow;        // how much of each colour they take, shadows on the rest
    vec4 moved;         // by a metre a second since the step that is drawn, w: 0 = nothing
    ivec4 light;        // lights of the scene, slices of a slab, slabs, where in `lists` their places are
    vec4 scatter;       // Volumes/scattering.glsl
    int skySlices;      // of a slab, 0: there is none
    float heatLight;    // Volumes/scattering.glsl: fireOf
    ivec2 unused;
    ivec4 low;          // the box round what it holds, bricks: written by the GPU
    ivec4 high;
};
layout(std430, set = 0, binding = 8) readonly buffer Volumes {
    mat4 worldFromClip;
    ivec4 count; // volumes, knots of the sight grid (0: there is none), where in `lists` the tiles are (-1: nowhere)
    VolumeRecord items[];
} volumes;
// Of each volume how much of a light gets to a place, over the box round its bricks: four
// lights a slab along z, a channel each. Then the same of the sky (Volumes/scattering.glsl).
layout(set = 0, binding = 14) uniform sampler smoothly;
layout(set = 0, binding = 15) uniform texture3D volumeLight[];

// Lights of a crowd end where they hardly show (Scene3D/Render/SceneClusters.h).
float fadeOf(LightRecord light, float away) {
    if (light.reach.x <= 0.0) {
        return 1.0;
    }
    float share = away / light.reach.x;
    float left = clamp(1.0 - share * share * share * share, 0.0, 1.0);
    return left * left;
}

// 0..1 over the box round the bricks of a volume, from 0..1 over its grid.
vec3 boxFrom(int volume, vec3 uv) {
    VolumeRecord v = volumes.items[volume];
    vec3 low = vec3(v.low.xyz) * 8.0 / v.grid.xyz;
    vec3 high = vec3(v.high.xyz) * 8.0 / v.grid.xyz;
    return (uv - low) / max(high - low, 1e-6);
}
// Metres along a ray in which it is within a box.
vec2 spanOf(int volume, vec3 eye, vec3 way) {
    VolumeRecord v = volumes.items[volume];
    if (any(greaterThanEqual(v.low.xyz, v.high.xyz))) {
        return vec2(0.0); // it is empty
    }
    vec3 o = (volumes.items[volume].gridFromWorld * vec4(eye, 1.0)).xyz;
    vec3 d = mat3(volumes.items[volume].gridFromWorld) * way;
    d = mix(d, vec3(1e-9), lessThan(abs(d), vec3(1e-9)));
    vec3 a = (vec3(v.low.xyz) * 8.0 / v.grid.xyz - o) / d;
    vec3 b = (vec3(v.high.xyz) * 8.0 / v.grid.xyz - o) / d;
    vec3 low = min(a, b);
    vec3 high = max(a, b);
    return vec2(max(max(low.x, max(low.y, low.z)), 0.0), min(high.x, min(high.y, high.z)));
}
// Share of light `light` that gets through to a point of the grid (0..1).
float reachOf(int volume, int light, vec3 uv) {
    VolumeRecord v = volumes.items[volume];
    int place = light < v.light.x ? int(lists[v.light.w + light]) : -1;
    if (place < 0) {
        return 1.0;
    }
    uv = boxFrom(volume, uv);
    float slices = float(v.light.y);
    float slab = float(place / LightsASlab);
    float z = (slab + clamp(uv.z * slices, 0.5, slices - 0.5) / slices) / float(v.light.z);
    return textureLod(sampler3D(volumeLight[nonuniformEXT(2 * volume)], smoothly), vec3(uv.xy, z), 0.0)[place % LightsASlab];
}
// The same of way `i` out of the sky.
float skyReachOf(int volume, int i, vec3 uv) {
    float slices = float(volumes.items[volume].skySlices);
    if (slices <= 0.0) {
        return 1.0;
    }
    uv = boxFrom(volume, uv);
    float z = (float(i / LightsASlab) + clamp(uv.z * slices, 0.5, slices - 0.5) / slices) * 0.5;
    return textureLod(sampler3D(volumeLight[nonuniformEXT(2 * volume + 1)], smoothly), vec3(uv.xy, z), 0.0)[i % LightsASlab];
}
// What one volume leaves of a light at `world` (Beer-Lambert over its whole way through
// it). Behind the volume that is what is left where the way to the light enters it.
vec3 shadowOfVolume(int volume, int light, vec3 world, vec3 toLight, float distanceToLight) {
    VolumeRecord v = volumes.items[volume];
    if (v.shadow.w <= 0.0) {
        return vec3(1.0);
    }
    vec2 span = spanOf(volume, world, toLight);
    if (span.x >= min(span.y, distanceToLight)) {
        return vec3(1.0);
    }
    float open = reachOf(volume, light, (v.gridFromWorld * vec4(world + toLight * span.x, 1.0)).xyz);
    return pow(vec3(max(open, 1e-6)), v.shadow.rgb * v.shadow.w);
}
// And all of them, but `except`.
vec3 shadowOfVolumes(int light, vec3 world, vec3 toLight, float distanceToLight, int except) {
    vec3 open = vec3(1.0);
    for (int v = 0; v < volumes.count.x; ++v) {
        open *= v == except ? vec3(1.0) : shadowOfVolume(v, light, world, toLight, distanceToLight);
    }
    return open;
}
