#version 450
#extension GL_GOOGLE_include_directive : require

// Meshes and cards; FX_SHADOW: seen by a light or projector.

#include "Scene3D/scene.glsl"

layout(set = 1, binding = 5) uniform sampler2D depthMap;

layout(location = 0) in vec3 inPosition;
layout(location = 1) in vec3 inNormal;
layout(location = 2) in vec2 inUv;
layout(location = 3) in vec4 inTangent;
layout(location = 4) in vec3 inNextPosition;

invariant gl_Position; // the passes of a frame compare depths of the same surface

layout(location = 0) out vec3 outWorld;
layout(location = 1) out vec2 outUv;
layout(location = 2) flat out int outDraw;
layout(location = 3) out vec4 outProjected; // clip space of the projector
layout(location = 4) out vec3 outSeenFrom;  // where the point was when it was projected
#ifndef FX_SHADOW
layout(location = 5) out vec3 outNormal;
layout(location = 6) out vec4 outTangent;
layout(location = 7) out vec4 outClip;
layout(location = 8) out vec4 outNextClip;
#endif

float reliefAt(DrawRecord draw, vec2 uv) {
    vec4 value = textureLod(depthMap, vec2(uv.x, 1.0 - uv.y), 0.0);
    return (draw.bits & DepthDistance) != 0 ? -draw.relief.x * value.r * step(0.5, value.a) : draw.relief.x * value.r;
}

vec3 unit(vec3 v) {
    float square = dot(v, v);
    return square > 0.0 ? v * inversesqrt(square) : v;
}

void main() {
    DrawRecord draw = draws[gl_InstanceIndex];
    vec3 position = inPosition;
    vec3 normal = inNormal;
    vec3 next = inNextPosition;
    position = mix(position, next, draw.relief.w);
    if ((draw.flags.z & HasDepthMap) != 0) {
        vec2 cell = draw.relief.yz;
        vec2 low = max(inUv - cell, 0.0);
        vec2 high = min(inUv + cell, 1.0);
        float here = reliefAt(draw, inUv);
        float dx = reliefAt(draw, vec2(high.x, inUv.y)) - reliefAt(draw, vec2(low.x, inUv.y));
        float dy = reliefAt(draw, vec2(inUv.x, high.y)) - reliefAt(draw, vec2(inUv.x, low.y));
        position.z += here;
        next.z += here;
        normal = normalize(vec3(-dx / (high.x - low.x), -dy / (high.y - low.y), 1.0));
    }
    vec4 world = draw.model * vec4(position, 1.0);
    outWorld = world.xyz;
    outUv = inUv;
    outDraw = gl_InstanceIndex;
    vec4 seenFrom = draw.projectorModel * vec4(position, 1.0);
    outSeenFrom = seenFrom.xyz;
    outProjected = draw.flags.w >= 0 ? projectors[draw.flags.w].viewProjection * seenFrom : vec4(0.0);
#ifdef FX_SHADOW
    gl_Position = shadowViews[pass.view].viewProjection * world;
#else
    // Unit vectors at the vertices, whatever the scale; not between them (MikkTSpace).
    outNormal = unit(mat3(draw.normal) * normal);
    outTangent = vec4(unit(mat3(draw.model) * inTangent.xyz), inTangent.w * ((draw.bits & Mirrored) != 0 ? -1.0 : 1.0));
    outClip = camera.viewProjection * world;
    outNextClip = camera.nextViewProjection * (draw.nextModel * vec4(next, 1.0));
    gl_Position = outClip;
    gl_Position.z *= 1.0 + draw.surface.w;
    gl_Position.xy += pass.jitter * gl_Position.w;
#endif
}
