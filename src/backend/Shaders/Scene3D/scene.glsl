// The blocks of one render (Scene3D/Render/SceneFrameData.h), set 0.

const float Pi = 3.14159265358979323846;

const int ShadingPbr = 0;
const int ShadingUnlit = 1;
const int ShadingShadowCatcher = 2;
const int AlphaOpaque = 0;
const int AlphaCutout = 1;
const int AlphaBlend = 2;

// DrawRecord::Flag
const int FrontOnly = 1;
const int Occluded = 2;
const int Mirrored = 4;
const int DepthDistance = 8;
const int FacesCamera = 16;

// Bits of DrawRecord.flags.z: TextureSlot, then the depth map.
const int HasBaseColor = 1;
const int HasMetallic = 2;
const int HasRoughness = 4;
const int HasNormal = 8;
const int HasEmission = 16;
const int HasDepthMap = 32;

struct DrawRecord {
    mat4 model;
    mat4 normal;
    mat4 nextModel;
    mat4 projectorModel;
    vec4 baseColor;
    vec4 emission;
    vec4 surface;
    vec4 relief;
    ivec4 flags;
    int bits;
    float scatter; // of water, 1 / m
    vec2 glass;    // transmission, index of refraction
    vec4 water;    // depth (0: none), foam, ripples, seconds
    vec2 rock;     // strength, metres of its largest forms
    vec2 unused;
};
struct LightRecord {
    vec4 position;
    vec4 direction;
    vec4 color;
    vec4 shadow;
    vec4 reach; // metres it goes, 0 = any distance; 1 = casts shadows; area
    vec4 across;
    vec4 up;
};
struct ShadowRecord {
    mat4 viewProjection;
    vec4 shape;
    // Of a dome light: its direction, tangent of its half angle; how it shows a white
    // surface that faces it.
    vec4 toLight;
    vec4 color;
};
// The environment as lights with shadows (SceneFrameData.h), behind the other views.
const int DomeLights = 32;
const int DomeTexels = 1024;
struct ProjectorRecord {
    mat4 viewProjection;
    vec4 position;
};

layout(std140, set = 0, binding = 0) uniform Camera {
    mat4 viewProjection;
    mat4 view;
    mat4 nextViewProjection;
    mat4 environmentFromWorld;
    vec4 position;
    vec4 ambient;
    vec4 environment;
    vec4 size;
    ivec4 counts;
    ivec4 display;
    vec4 slices;
    vec4 fog;      // Scene3D/fog.glsl: colour, 1 / m at its ground (0: there is none)
    vec4 fogShape; // its ground, metres to 1 / e of that or to its top, metres from the camera to the end of the way out, FogUp and others
    vec4 fogLook;  // how much it scatters ahead, metres before it begins, the most it hides, chunks
    vec4 fogCurve[32]; // up, then out
} camera;
layout(std430, set = 0, binding = 1) readonly buffer Draws { DrawRecord draws[]; };
layout(std430, set = 0, binding = 2) readonly buffer Lights { LightRecord lights[]; };
#ifdef FX_DOME
layout(std430, set = 0, binding = 3) buffer Shadows { ShadowRecord shadowViews[]; };
#else
layout(std430, set = 0, binding = 3) readonly buffer Shadows { ShadowRecord shadowViews[]; };
#endif
layout(std430, set = 0, binding = 4) readonly buffer Projectors { ProjectorRecord projectors[]; };

#ifndef FX_PATHS // they have their own
layout(push_constant) uniform Pass {
    vec2 jitter; // clip space, of a data pass at another sample
    int view;    // shadow pass: its layer
    int layer;   // surfaces into lists: the band
} pass;
#endif

// Render3DOptions::holdout: surfaces and smoke hide the particles and are not seen themselves.
bool isHoldout() { return camera.counts.y == 2; }

// LightKind
const int LightParallel = 0;
const int LightPoint = 1;
const int LightSpot = 2;
const int LightArea = 4;

// What arrives of a light at a distance in a direction, before its colour: the inverse
// square, the cone of a spot, an area as a disc of its size seen from before it.
float falloffOf(LightRecord light, vec3 toLight, float square) {
    int kind = int(light.position.w);
    float cosine = dot(-toLight, light.direction.xyz);
    if (kind == LightArea) {
        return max(cosine, 0.0) / max(square + light.reach.z / Pi, 1e-4);
    }
    float falloff = 1.0 / max(square, 1e-4);
    return kind == LightSpot ? falloff * smoothstep(light.direction.w, max(light.color.w, light.direction.w + 1e-5), cosine) : falloff;
}
