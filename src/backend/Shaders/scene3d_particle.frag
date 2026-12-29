#version 450
#extension GL_GOOGLE_include_directive : require
#extension GL_EXT_nonuniform_qualifier : require

// Particles in every pass:
//   (none)     spheres of the picture (FX_MULTISAMPLE: sample by sample)
//   FX_DEEP    the same with their distance, for deep pictures
//   FX_DATA    spheres into the layers
//   FX_SHADOW  spheres into a shadow map
//   FX_MEDIA   discs front to back, each under those before it, with what surfaces and
//              volumes do in front of it (mediumTo())
//   FX_FILL    discs as deep samples, as many as FX_COUNT counted

#if defined(FX_COUNT) || defined(FX_FILL)
layout(early_fragment_tests) in;
#endif

#include "Scene3D/scene.glsl"
#include "Scene3D/radiance.glsl"
#include "Scene3D/splats.glsl"

layout(set = 1, binding = 4) uniform sampler3D sightGrid; // scene3d_volume.comp
#ifdef FX_MEDIA
#include "Scene3D/lists.glsl"
#include "Scene3D/shadow.glsl"
#include "Scene3D/volumes.glsl"
#include "Scene3D/lighting.glsl"
#include "Scene3D/fog.glsl"
#include "Scene3D/detail.glsl"
#include "Scene3D/water.glsl"
#include "Scene3D/fragments.glsl"
#elif defined(FX_COUNT) || defined(FX_FILL)
#include "Scene3D/media.glsl"
#include "Scene3D/straight.glsl"
#endif

#if defined(FX_MULTISAMPLE) && !defined(FX_MEDIA)
layout(location = 0) sample in vec2 inCorner;
layout(location = 5) sample in vec3 inWorld;
#else
layout(location = 0) in vec2 inCorner;
layout(location = 5) in vec3 inWorld;
#endif
layout(location = 1) flat in vec4 inColor;
layout(location = 2) flat in vec4 inCentre;
layout(location = 3) flat in vec4 inNext;
layout(location = 4) flat in ivec2 inKind;
layout(location = 6) flat in float inOwn;

#if defined(FX_COUNT) || defined(FX_FILL) || defined(FX_MEDIA)

float discAt() {
    float r = dot(inCorner, inCorner);
    float edge = max(1.0 - r, 0.0);
    return inColor.a * edge * edge;
}
#ifdef FX_MEDIA
layout(location = 0) out vec4 outColor;

// The light the volumes have sent and their optical depth until `t` metres along the ray of a
// texel. Between two knots it goes on as through even smoke, for which this is exact.
vec4 sightAt(ivec2 p, float t) {
    int knots = volumes.count.y;
    int first = 0; // of four knots: the last ones that begin before t
    for (int half_ = knots / 8; half_ > 0; half_ /= 2) {
        first += texelFetch(sightGrid, ivec3(p, knots + first + half_), 0).x < t ? half_ : 0;
    }
    vec4 places = texelFetch(sightGrid, ivec3(p, knots + first), 0);
    int before = first * 4 - 1 + int(dot(vec4(lessThan(places, vec4(t))), vec4(1.0)));
    if (before < 0) {
        return vec4(0.0);
    }
    vec4 a = texelFetch(sightGrid, ivec3(p, before), 0);
    if (before == knots - 1) {
        return a;
    }
    vec4 b = texelFetch(sightGrid, ivec3(p, before + 1), 0);
    float from = places[before & 3];
    float to = (before & 3) == 3 ? texelFetch(sightGrid, ivec3(p, knots + first + 1), 0).x : places[(before & 3) + 1];
    float depth = mix(a.a, b.a, clamp((t - from) / max(to - from, 1e-6), 0.0, 1.0));
    float open = exp(-depth);
    float start = exp(-a.a);
    float last = exp(-b.a);
    float light = start - last > 1e-4 * start ? (start - open) / (start - last) : (t - from) / max(to - from, 1e-6);
    return vec4(mix(a.rgb, b.rgb, clamp(light, 0.0, 1.0)), depth);
}
// All volumes between the eye and `t` metres along the ray: what they send, and how
// much they let through.
vec4 sightOf(float t) {
    ivec2 size = textureSize(sightGrid, 0).xy;
    vec2 at = gl_FragCoord.xy * camera.size.zw * vec2(size) - 0.5;
    ivec2 p = ivec2(floor(at));
    vec2 share = at - vec2(p);
    vec4 all = vec4(0.0);
    for (int i = 0; i < 4; ++i) {
        ivec2 corner = ivec2(i & 1, i >> 1);
        float weight = (corner.x == 1 ? share.x : 1.0 - share.x) * (corner.y == 1 ? share.y : 1.0 - share.y);
        all += weight > 0.0 ? weight * sightAt(clamp(p + corner, ivec2(0), size - 1), t) : vec4(0.0);
    }
    return vec4(all.rgb, exp(-all.a));
}
const int HasSurfaces = 1; // pass.view

// Light and what gets through, of smoke that goes on from `before` to `after`.
void goOn(vec4 before, vec4 after, inout vec3 light, inout float open) {
    if (before.a > 1e-5) {
        light += open * max(after.rgb - before.rgb, 0.0) / before.a;
        open *= min(after.a, before.a) / before.a;
    } else {
        open = 0.0;
    }
}
// Everything see-through but the discs between the eye and `t` metres along the ray.
vec4 mediumTo(float t) {
    vec3 light = vec3(0.0);
    float open = 1.0;
    vec4 before = vec4(0.0, 0.0, 0.0, 1.0);
    bool smokes = volumes.count.y > 0;
    float entered = (pass.view & HasSurfaces) != 0 && startsInWater() ? 0.0 : -1.0; // water, metres
    vec3 thick = takenAtStart();
    if ((pass.view & HasSurfaces) != 0) {
        for (uint i = heads[headOf(ivec2(gl_FragCoord.xy))]; i != ListEnd;) {
            Fragment f = fragments[i];
            i = f.next;
            if (f.depth <= gl_FragCoord.z) {
                break;
            }
            if (smokes) {
                vec4 there = volumes.worldFromClip * vec4(gl_FragCoord.xy * camera.size.zw * 2.0 - 1.0 - pass.jitter, f.depth, 1.0);
                vec4 after = sightOf(length(there.xyz / there.w - camera.position.xyz));
                goOn(before, after, light, open);
                before = after;
            }
            if (isWater(f)) {
                float there = metresTo(f.depth, gl_FragCoord.xy);
                thick = takenIn(f);
                if ((f.coverage & IntoWater) == 0u && entered >= 0.0) {
                    open *= dot(exp(-thick * (there - entered)), vec3(1.0 / 3.0));
                }
                entered = (f.coverage & IntoWater) != 0u ? there : -1.0;
            }
            vec4 color = colorOf(f) * float(bitCount(f.coverage & SampleBits)) / float(Samples);
            light += open * color.rgb;
            open *= 1.0 - color.a;
        }
    }
    if (entered >= 0.0) {
        open *= dot(exp(-thick * max(t - entered, 0.0)), vec3(1.0 / 3.0));
    }
    if (smokes) {
        goOn(before, sightOf(t), light, open);
    }
    return vec4(light, open);
}
#endif

void main() {
#ifdef FX_COUNT
    atomicAdd(offsets[pixelIndex()], 1u);
#else
    float alpha = clamp(discAt(), 0.0, 1.0);
    vec4 color = vec4(inColor.rgb * alpha, inKind.x == LookGlow ? 0.0 : alpha);
#ifdef FX_FILL
    // Light without substance has no place in a deep picture: a trace of it.
    color.a = alpha > 0.0 ? max(color.a, TraceOfCover) : 0.0;
    float z = dot(vec4(camera.viewProjection[0][3], camera.viewProjection[1][3], camera.viewProjection[2][3], camera.viewProjection[3][3]), vec4(inWorld, 1.0));
    putSample(color, z, -256.0); // all of the pixel
#else
    int covered = 0;
    for (int s = 0; s < Samples; ++s) {
        covered |= gl_FragCoord.z >= texelFetch(opaqueDepth, ivec2(gl_FragCoord.xy), s).r ? 1 << s : 0;
    }
    if (covered == 0 || alpha <= 0.0) {
        discard;
    }
    gl_SampleMask[0] = covered;
    // A disc with colour c and opacity a, behind something that has sent L and lets T
    // through until there: with c T + a L for each, and all of that something under all
    // discs at the end, comes out exactly what cutting it at every disc gives.
    vec3 eye = camera.position.xyz;
    vec3 way = inWorld - eye;
    float t = length(way);
    way /= t;
    if (fogThere() && !startsInWater()) {
        float hides = fogHides(fogFrom(eye, way), t);
        color.rgb = color.rgb * (1.0 - hides) + color.a * hides * camera.fog.rgb * (fogLit(inWorld, way, false) + fogSky(way));
    }
    vec4 medium = mediumTo(t);
    // As a holdout it is laid over a picture that has all of that already.
    outColor = storable(isHoldout() ? color * medium.a : vec4(color.rgb * medium.a + color.a * medium.rgb, color.a));
#endif
#endif
}

#else

#ifndef FX_SHADOW
#include "Scene3D/shadow.glsl"
#include "Scene3D/lists.glsl"
#include "Scene3D/volumes.glsl"
#include "Scene3D/lighting.glsl"
#endif
#ifdef FX_DATA
layout(location = 0) out vec4 outDepth;
layout(location = 1) out vec4 outWorldNormal;
layout(location = 2) out vec4 outViewNormal;
layout(location = 3) out vec4 outPosition;
layout(location = 4) out vec4 outVelocity;
#elif !defined(FX_SHADOW)
layout(location = 0) out vec4 outColor;
#ifdef FX_DEEP
#include "Scene3D/numbers.glsl"
layout(location = 1) out float outDistance;
layout(location = 2) out vec4 outNumbers;
#endif
#endif

#if defined(FX_DATA) || defined(FX_DEEP)
vec2 velocityOf() {
    vec4 centre = camera.viewProjection * vec4(inCentre.xyz, 1.0);
    vec2 moved = inNext.w > 1e-6 && centre.w > 1e-6 ? inNext.xy / inNext.w - centre.xy / centre.w : vec2(0.0);
    return moved * vec2(0.5, -0.5) * camera.size.xy;
}
#endif

void main() {
#ifdef FX_SHADOW
    if (dot(inCorner, inCorner) > 1.0) {
        discard;
    }
#else
    // Where the ray meets the sphere; without extensions that need more.
    vec3 eye = camera.position.xyz;
    vec3 way = normalize(inWorld - eye);
    vec3 off = eye - inCentre.xyz;
    float b = dot(off, way);
    vec3 nearest = off - way * b;
    float h = inCentre.w * inCentre.w - dot(nearest, nearest);
    if (h < 0.0) {
        discard;
    }
    vec3 at = eye + way * (-b - sqrt(h));
    vec3 normal = normalize(at - inCentre.xyz);
    vec4 clip = camera.viewProjection * vec4(at, 1.0);
    gl_FragDepth = clamp(clip.z / clip.w, 0.0, 1.0);
#ifdef FX_DATA
    outDepth = vec4(vec3(camera.counts.w == 1 ? 1.0 / max(clip.w, 1e-6) : clip.w), 1.0);
    outWorldNormal = vec4(normal, 1.0);
    outViewNormal = vec4(normalize(mat3(camera.view) * normal), 1.0);
    outPosition = vec4(at, 1.0);
    outVelocity = vec4(velocityOf(), 0.0, 1.0);
#else
    Surface s;
    s.position = at;
    s.view = -way;
    s.normal = s.geometric = normal;
    s.base = max(inColor.rgb, 0.0);
    s.emission = vec3(0.0);
    s.metallic = 0.0;
    s.roughness = 0.6;
    s.alpha = 1.0;
    s.base *= 1.0 - inOwn;
    vec3 body = s.base;
    vec3 color = camera.counts.y == 1 ? body * (0.25 + 0.75 * max(dot(normal, s.view), 0.0)) : lit(s);
    outColor = storable(vec4(color + max(inColor.rgb, 0.0) * inOwn, 1.0));
#ifdef FX_DEEP
    outDistance = clip.w;
    outNumbers = vec4(foldedOf(normal), velocityOf());
#endif
#endif
#endif
}
#endif
