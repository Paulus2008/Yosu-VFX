#version 450
#extension GL_GOOGLE_include_directive : require
#extension GL_EXT_nonuniform_qualifier : require

// Smoke and fire along the ray of a pixel (drawn over the whole picture):
//   FX_DATA    the place where it hides half of what is behind
//   FX_FILL    pieces of the ray as deep samples with front and back, as many as
//              FX_COUNT counted

#include "Scene3D/scene.glsl"
#include "Scene3D/lists.glsl"
#include "Scene3D/volumes.glsl"
#include "Scene3D/shadow.glsl"
#include "Scene3D/march.glsl"
#ifndef FX_DATA
#include "Scene3D/media.glsl"
#endif

const int StepsAPiece = 8; // of a deep picture
const int MostDeepPieces = 64;

#ifdef FX_DATA
layout(location = 0) out vec4 outDepth;
layout(location = 1) out vec4 outWorldNormal;
layout(location = 2) out vec4 outViewNormal;
layout(location = 3) out vec4 outPosition;
layout(location = 4) out vec4 outVelocity;

void main() {
    Ray ray = rayOf(gl_FragCoord.xy);
    float open = 1.0;
    float t = ray.from;
    float end = t;
    bool found = false;
    int thickest = 0; // the volume that is most of it there
    int pieces = mostPieces(ray);
    for (int i = 0; i < pieces && !found && nextPiece(ray, t, end); ++i) {
        float absorbed = 0.0;
        float most = 0.0;
        for (int n = 0; n < ray.near.count; ++n) {
            int v = entryOf(ray.near, n);
            float here = scalarsAt(v, uvOf(v, ray.eye + ray.way * (0.5 * (t + end)))).x * volumes.items[v].smoke.w;
            thickest = here > most ? v : thickest;
            most = max(most, here);
            absorbed += here;
        }
        float next = open * exp(-absorbed * (end - t));
        if (next < 0.5) {
            t += log(open / 0.5) / absorbed;
            found = true;
        } else {
            open = next;
            t = end;
        }
    }
    if (!found) {
        discard;
    }
    VolumeRecord v = volumes.items[thickest];
    vec3 world = ray.eye + ray.way * t;
    vec3 uv = uvOf(thickest, world);
    vec3 texel = 1.0 / v.grid.xyz;
    vec3 slope = vec3(scalarsAt(thickest, uv + vec3(texel.x, 0, 0)).x - scalarsAt(thickest, uv - vec3(texel.x, 0, 0)).x,
                      scalarsAt(thickest, uv + vec3(0, texel.y, 0)).x - scalarsAt(thickest, uv - vec3(0, texel.y, 0)).x,
                      scalarsAt(thickest, uv + vec3(0, 0, texel.z)).x - scalarsAt(thickest, uv - vec3(0, 0, texel.z)).x);
    vec3 normal = -(transpose(mat3(v.gridFromWorld)) * (slope * v.grid.xyz));
    normal = dot(normal, normal) > 1e-12 ? normalize(normal) : -ray.way;
    vec4 clip = camera.viewProjection * vec4(world, 1.0);
    gl_FragDepth = clamp(clip.z / clip.w, 0.0, 1.0);
    outDepth = vec4(vec3(camera.counts.w == 1 ? 1.0 / max(clip.w, 1e-6) : clip.w), 1.0);
    outWorldNormal = vec4(normal, 1.0);
    outViewNormal = vec4(normalize(mat3(camera.view) * normal), 1.0);
    outPosition = vec4(world, 1.0);
    vec3 local = (inverse(v.model) * vec4(world, 1.0)).xyz;
    vec4 later = camera.nextViewProjection * (v.nextModel * vec4(local + velocityAt(thickest, uv) * v.fire.w, 1.0));
    vec2 moved = later.w > 1e-6 && clip.w > 1e-6 ? later.xy / later.w - clip.xy / clip.w : vec2(0.0);
    outVelocity = vec4(moved * vec2(0.5, -0.5) * camera.size.xy, 0.0, 1.0);
}

#else

// Every volume in samples of its own: where they overlap the deep picture mixes them.
void main() {
    Ray ray = rayOf(gl_FragCoord.xy);
    float solid = texelFetch(opaqueDistance, ivec2(gl_FragCoord.xy), 0).r; // view z, 0 = nothing there
    for (int n = 0; n < ray.near.count; ++n) {
        int v = entryOf(ray.near, n);
        vec2 span = spanAt(ray, n);
        float to = min(span.y, solid > 0.0 ? solid / ray.forward : 1e30);
        float step_ = stepOf(span, v);
        float piece = max(step_ * float(StepsAPiece), (span.y - span.x) / float(MostDeepPieces));
        for (int p = 0; p < MostDeepPieces; ++p) {
            float from = span.x + float(p) * piece;
            float end = min(from + piece, to);
            if (from >= end) {
                break;
            }
            int steps = max(int(ceil((end - from) / step_)), 1);
            float length_ = (end - from) / float(steps);
            float there = 0.0;
            vec3 light = vec3(0.0);
            float open = 1.0;
            for (int i = 0; i < steps; ++i) {
                vec3 world = ray.eye + ray.way * (from + (float(i) + 0.5) * length_);
                vec4 value = scalarsAt(v, uvOf(v, world));
                there += value.x + value.w;
#ifdef FX_FILL
                float absorbed = 0.0;
                vec3 sent = vec3(0.0);
                mediumAt(v, ray, world, absorbed, sent);
                pass_(absorbed, sent, length_, light, open);
#endif
            }
            if (there > 0.0) {
#ifdef FX_COUNT
                atomicAdd(offsets[pixelIndex()], 1u);
#else
                putSample(vec4(light, max(1.0 - open, 1.0 / 4096.0)), from * ray.forward, end * ray.forward);
#endif
            }
        }
    }
}
#endif
