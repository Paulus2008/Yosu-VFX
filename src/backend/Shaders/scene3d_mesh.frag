#version 450
#extension GL_GOOGLE_include_directive : require
#extension GL_EXT_nonuniform_qualifier : require

// One shader source for every pass over the meshes:
//   (none)     the picture: premultiplied colour of what is there
//   FX_COLLECT see-through surfaces before what is opaque into the list of the pixel
//              (Scene3D/fragments.glsl; FX_MULTISAMPLE: shaded once, with its samples)
//   FX_SOLID   what is opaque in a deep picture: colour, distance and numbers
//   FX_FILL    see-through surfaces into the deep samples (Shaders/deep.comp), as
//              many as FX_COUNT counted: what is not there gets alpha 0
//   FX_DATA    the layers (SceneLayer), numbers as they are
//   FX_REFLECT onto the picture: what opaque surfaces reflect of itself
//   FX_SHADOW  depth of what casts a shadow

#if defined(FX_COUNT) || defined(FX_FILL)
layout(early_fragment_tests) in;
#endif

#ifdef FX_COUNT
#include "Scene3D/scene.glsl"
layout(set = 2, binding = 0, std430) buffer Offsets { uint offsets[]; };

void main() {
    atomicAdd(offsets[uint(gl_FragCoord.y) * uint(camera.size.x) + uint(gl_FragCoord.x)], 1u);
}
#else

#include "Scene3D/scene.glsl"
#include "Scene3D/detail.glsl"
#include "Scene3D/water.glsl"
#include "Scene3D/radiance.glsl"
#ifndef FX_SHADOW
#include "Scene3D/shadow.glsl"
#endif
#include "Scene3D/surface.glsl"

layout(location = 0) in vec3 inWorld;
layout(location = 1) in vec2 inUv;
layout(location = 2) flat in int inDraw;
layout(location = 3) in vec4 inProjected;
layout(location = 4) in vec3 inSeenFrom;
#ifndef FX_SHADOW
#include "Scene3D/lists.glsl"
#include "Scene3D/volumes.glsl"
#include "Scene3D/lighting.glsl"
#if defined(FX_REFLECT) || defined(FX_COLLECT)
#include "Scene3D/reflection.glsl"
#endif
layout(location = 5) in vec3 inNormal;
layout(location = 6) in vec4 inTangent;
#if defined(FX_SOLID) || defined(FX_FILL)
#define Within centroid // distances of a steep surface may not reach beyond its edge
#else
#define Within
#endif
layout(location = 7) Within in vec4 inClip;
layout(location = 8) Within in vec4 inNextClip;
#endif

#ifdef FX_COLLECT
#include "Scene3D/fragments.glsl"
#include "Scene3D/coverage.glsl"

uint coverage;
uint bend = 0u;
void put(vec3 color, float alpha) {
    if (coverage == 0u || gl_HelperInvocation) {
        return;
    }
    uint at = atomicAdd(wanted[pass.layer], 1u);
    if (at < uint(fragments.length())) {
        vec4 stored = storable(vec4(color * alpha, alpha));
        uint next = atomicExchange(heads[headOf(ivec2(gl_FragCoord.xy))], at);
        fragments[at] = Fragment(next, gl_FragCoord.z, packHalf2x16(stored.rg), packHalf2x16(stored.ba), coverage, bend);
    }
}
#endif

#ifndef FX_SHADOW
float footprintHere() { return max(length(dFdx(inWorld)), length(dFdy(inWorld))); } // metres a pixel sees of the surface
#endif
#if defined(FX_COLLECT) || defined(FX_FILL)
// The surface of water: what it reflects and its foam, premultiplied. The rest goes
// through.
vec4 waterOf(Surface s, DrawRecord draw, float foam, bool enters) {
    if (!enters) {
        return vec4(0.0);
    }
    float n = (draw.glass.y - 1.0) / (draw.glass.y + 1.0);
    s.metallic = 1.0;
    s.base = vec3(n * n);
    vec3 color = lit(s);
#ifdef FX_COLLECT
    color = max(color + seenReflection(s), min(color, 0.0));
#endif
    float alpha = fresnel(s.base, max(dot(s.normal, s.view), 0.0)).r;
    if (foam > 0.0) {
        s.metallic = 0.0;
        s.base = vec3(0.85);
        s.roughness = 0.9;
        color = mix(color, lit(s), foam);
        alpha = mix(alpha, 1.0, foam);
    }
    return vec4(color, alpha);
}
#endif
#ifdef FX_COLLECT
// Where what lies behind is seen, as if the light bent once, at this surface.
uint bendOf(Surface s, float index) {
    float here = metresTo(gl_FragCoord.z, gl_FragCoord.xy);
    float behind = metresTo(texelFetch(opaqueDepth, ivec2(gl_FragCoord.xy), 0).r, gl_FragCoord.xy);
    float way = min(behind > 0.0 ? max(behind - here, 0.0) : 1e30, 0.5 * here);
    vec4 there = camera.viewProjection * vec4(s.position + refract(-s.view, s.normal, 1.0 / max(index, 1.0)) * way, 1.0);
    vec2 off = there.w > 1e-4 ? (there.xy / there.w * 0.5 + 0.5) * camera.size.xy - gl_FragCoord.xy : vec2(0.0);
    return packSnorm2x16(off / (camera.size.y * BendRange));
}
#endif

#if defined(FX_FILL) || defined(FX_DATA) || defined(FX_SOLID)
// Pixels to the right and up until the next frame.
vec2 velocityOf() {
    vec2 moved = inNextClip.w > 1e-6 && inClip.w > 1e-6 ? inNextClip.xy / inNextClip.w - inClip.xy / inClip.w : vec2(0.0);
    return moved * vec2(0.5, -0.5) * camera.size.xy;
}
#endif

#ifdef FX_FILL
#include "Scene3D/numbers.glsl"
struct DeepSample {
    uint rg;
    uint ba;
    float front;
    float back;
};
layout(set = 2, binding = 0, std430) buffer Offsets { uint offsets[]; };
layout(set = 2, binding = 1, std430) writeonly buffer Samples { DeepSample samples[]; };
layout(set = 2, binding = 2, std430) writeonly buffer NumbersOf { Numbers numbers[]; }; // where pass.layer says so
vec3 seenNormal;

void put(vec3 color, float alpha) {
    uint at = atomicAdd(offsets[uint(gl_FragCoord.y) * uint(camera.size.x) + uint(gl_FragCoord.x)], 0xFFFFFFFFu) - 1u;
    if (at < uint(samples.length())) {
        vec4 stored = storable(vec4(color * alpha, alpha));
        samples[at] = DeepSample(packHalf2x16(stored.rg), packHalf2x16(stored.ba), inClip.w, -float(1 + gl_SampleMaskIn[0]));
        if (pass.layer != 0) {
            numbers[at] = Numbers(packedNormal(foldedOf(seenNormal)), packHalf2x16(velocityOf()), uint[3](None, None, None));
        }
    }
}
#elif defined(FX_DATA)
layout(location = 0) out vec4 outDepth;
layout(location = 1) out vec4 outWorldNormal;
layout(location = 2) out vec4 outViewNormal;
layout(location = 3) out vec4 outPosition;
layout(location = 4) out vec4 outVelocity;
#elif !defined(FX_SHADOW) && !defined(FX_COLLECT)
layout(location = 0) out vec4 outColor;
#ifdef FX_SOLID
#include "Scene3D/numbers.glsl"
layout(location = 1) out float outDistance;
layout(location = 2) out vec4 outNumbers;
#endif

void put(vec3 color, float alpha) {
    outColor = storable(vec4(color * alpha, alpha));
#ifdef FX_SOLID
    outDistance = inClip.w;
#endif
}
#endif

void main() {
    DrawRecord draw = draws[inDraw];
#ifdef FX_SHADOW
    // See-through surfaces cast the shadow of what is more there than not.
    float alpha = baseColorOf(draw, inUv, inProjected, inSeenFrom, vec3(0.0)).a;
    if (alpha < (draw.flags.y == AlphaCutout ? draw.emission.w : 0.5)) {
        discard;
    }
#else
#ifdef FX_COLLECT
    coverage = uint(coveredSamples());
#endif
    vec3 toViewer = camera.position.xyz - inWorld;
    vec3 facet = cross(dFdx(inWorld), dFdy(inWorld));
    vec3 view = normalize(toViewer);
    vec3 normal = (draw.bits & FacesCamera) != 0 || dot(inNormal, inNormal) < 1e-12 ? facet : inNormal;
    normal = dot(normal, normal) > 0.0 ? normalize(normal) : view;
    // To the side that is seen, by the triangle: a smooth normal may already look
    // away at the rim.
    float side = 1.0;
    if ((draw.bits & FacesCamera) != 0) {
        side = dot(normal, view) >= 0.0 ? 1.0 : -1.0;
    } else {
        side = gl_FrontFacing != ((draw.bits & Mirrored) != 0) ? 1.0 : -1.0;
    }
    vec3 outward = normal;
    normal *= side;

#ifdef FX_FILL
    seenNormal = normal;
#endif
    vec4 base = baseColorOf(draw, inUv, inProjected, inSeenFrom, outward);
    if (!isThere(draw, base.a)) {
#ifdef FX_FILL
        put(vec3(0.0), 0.0);
        return;
#else
        discard;
#endif
    }
#if !defined(FX_COLLECT) && !defined(FX_FILL) && !defined(FX_SOLID) && !defined(FX_DATA)
    if (isHoldout()) { // its depth is all
        outColor = vec4(0.0);
        return;
    }
#endif
    Surface s;
    s.position = inWorld;
    s.view = view;
    s.geometric = normal;
    s.normal = mappedNormal(draw, inUv, normal, inTangent, side);
    s.base = max(base.rgb, 0.0);
    s.alpha = draw.flags.y == AlphaBlend ? clamp(base.a, 0.0, 1.0) : 1.0;
    s.roughness = clamp(draw.surface.y * ((draw.flags.z & HasRoughness) != 0 ? texture(roughnessPicture, pictureAt(inUv)).g : 1.0), 0.0, 1.0);
    addRock(draw, inWorld, footprintHere(), side, s.normal, s.base, s.roughness);
    float foam = 0.0;
    if (isWaterDraw(draw)) {
        WaterLayers water = waterAt(draw, inWorld, inUv.x, inUv.y, footprintHere(), s.normal, s.roughness);
        s.normal = water.normal;
        s.roughness = water.roughness;
        foam = water.foam;
    }

#ifdef FX_DATA
    float z = inClip.w;
    outDepth = vec4(vec3(camera.counts.w == 1 ? 1.0 / max(z, 1e-6) : z), 1.0);
    outWorldNormal = vec4(s.normal, 1.0);
    outViewNormal = vec4(normalize(mat3(camera.view) * s.normal), 1.0);
    outPosition = vec4(inWorld, 1.0);
    outVelocity = vec4(velocityOf(), 0.0, 1.0);
#else
#ifdef FX_FILL
    seenNormal = s.normal;
#elif defined(FX_SOLID)
    outNumbers = vec4(foldedOf(s.normal), velocityOf());
#endif
    s.emission = draw.emission.rgb;
    if ((draw.flags.z & HasEmission) != 0) {
        s.emission *= texture(emissionPicture, pictureAt(inUv)).rgb;
    }
    s.metallic = clamp(draw.surface.x * ((draw.flags.z & HasMetallic) != 0 ? texture(metallicPicture, pictureAt(inUv)).b : 1.0), 0.0, 1.0);

#ifdef FX_REFLECT
    if (draw.flags.x != ShadingPbr) {
        discard;
    }
    // No more than what is there may go: what surrounds it was summed in another way.
    vec4 own = texelFetch(seenColor, ivec2(gl_FragCoord.xy), 0);
    put(max(seenReflection(s), -own.rgb / max(own.a, 1e-3)), 1.0);
    return;
#endif

    vec3 color;
#ifdef FX_COLLECT
    if (coverage == 0u) {
        return; // after the last picture that needs its neighbours
    }
#endif
    if (draw.flags.x == ShadingShadowCatcher) {
        put(vec3(0.0), camera.counts.y == 0 ? shadowed(s) * draw.baseColor.a : 0.0);
        return;
    }
#if defined(FX_COLLECT) || defined(FX_FILL)
    if (draw.water.x > 0.0 && camera.counts.y != 1 && camera.display.x != 2) {
        // A smoothed normal at a rim may point away from the eye: it would mirror nothing.
        const float Least = 0.05;
        float facing = dot(s.normal, s.view);
        if (facing < Least) {
            s.normal = normalize(s.normal + s.view * (Least - facing));
        }
        vec4 water = waterOf(s, draw, foam, side > 0.0);
#ifdef FX_COLLECT
        coverage |= InWater | (side > 0.0 ? IntoWater : 0u) | uint(inDraw) << WaterDraw;
        bend = side > 0.0 ? bendOf(s, draw.glass.y) : 0u;
#endif
        put(water.rgb / max(water.a, 1e-4), water.a);
        return;
    }
#endif
    if (isHoldout()) {
        color = vec3(0.0);
    } else if (camera.display.x == 2) {
        color = s.base; // wireframe
    } else if (draw.flags.x == ShadingUnlit) {
        color = base.rgb + s.emission;
    } else if (camera.counts.y == 1) {
        // Primitive: a light from the viewer, nothing of the scene.
        color = s.base * (0.25 + 0.75 * max(dot(s.normal, s.view), 0.0)) + s.emission;
    } else {
        color = lit(s) + s.emission;
#ifdef FX_COLLECT
        color = max(color + seenReflection(s), min(color, 0.0));
#endif
    }
    put(color, s.alpha);
#endif
#endif
}
#endif
