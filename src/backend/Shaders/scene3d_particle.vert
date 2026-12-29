#version 450
#extension GL_GOOGLE_include_directive : require

// A particle as a square that faces the viewer. FX_SHADOW: seen by a light. FX_SOLID:
// spheres only; else what is see-through, front to back (FX_SORTED) or in any order.

#include "Scene3D/scene.glsl"
#include "Scene3D/splats.glsl"

layout(std430, set = 1, binding = 0) readonly buffer Looks { ParticleLook looks[]; };
#include "Scene3D/looks.glsl"
layout(std430, set = 1, binding = 1) readonly buffer Simulations { SimulationRecord simulations[]; };
layout(std430, set = 1, binding = 2) readonly buffer Splats { Splat splats[]; };
layout(std430, set = 1, binding = 3) readonly buffer Order { uvec2 order[]; }; // front to back: distance, splat

layout(location = 0) out vec2 outCorner; // -1..1
layout(location = 1) flat out vec4 outColor; // rgb, opacity
layout(location = 2) flat out vec4 outCentre; // world, radius
layout(location = 3) flat out vec4 outNext;   // clip space a frame later
layout(location = 4) flat out ivec2 outKind;  // look, its place
layout(location = 5) out vec3 outWorld;       // on the square
layout(location = 6) flat out float outOwn;   // share of its colour that is its own light

void main() {
#if defined(FX_SOLID)
    int number = gl_InstanceIndex;
#elif defined(FX_SORTED)
    int number = int(order[gl_InstanceIndex].y);
#else
    int number = splats.length() - 1 - gl_InstanceIndex;
#endif
    Splat splat = splats[number];
    uint index = splat.look;
    Shown shown = shownOf(splat);
    ivec4 kind = looks[index].kind;
    int simulation = kind.z;
    mat4 model = simulations[simulation].model;
    vec4 time = simulations[simulation].time;
    vec4 velocity = splat.velocity;
    vec4 position = vec4(splat.position.xyz + velocity.xyz * time.y, splat.position.w);
    gl_Position = vec4(2.0, 2.0, 2.0, 1.0); // nowhere
    outCorner = vec2(0.0);
    outColor = vec4(0.0);
    outCentre = vec4(0.0);
    outNext = vec4(0.0, 0.0, 0.0, 1.0);
    outKind = ivec2(kind.x, int(index));
    outWorld = vec3(0.0);
    outOwn = 0.0;
    float radius = shown.radius * scaleOf(model);
    outColor = shown.color;
    outOwn = shown.own;
    if (radius <= 0.0 || outColor.a <= 0.0) {
        return;
    }
    vec3 centre = (model * vec4(position.xyz, 1.0)).xyz;
    vec3 later = (simulations[simulation].nextModel * vec4(position.xyz + velocity.xyz * time.x, 1.0)).xyz;

    // The square, wide enough for the outline of the sphere in perspective.
    const vec2 Corners[6] = vec2[](vec2(-1, -1), vec2(1, -1), vec2(1, 1), vec2(-1, -1), vec2(1, 1), vec2(-1, 1));
    vec2 corner = Corners[gl_VertexIndex % 6];
#ifdef FX_SHADOW
    mat4 matrix = shadowViews[pass.view].viewProjection;
    vec3 forward = vec3(matrix[0][3], matrix[1][3], matrix[2][3]);
    forward = dot(forward, forward) > 1e-12 ? normalize(forward) // the view of a lamp; else a parallel light
                                            : -normalize(vec3(matrix[0][2], matrix[1][2], matrix[2][2]));
    vec3 right = normalize(cross(forward, abs(forward.y) < 0.9 ? vec3(0, 1, 0) : vec3(1, 0, 0)));
    vec3 up = cross(right, forward);
#else
    mat4 matrix = camera.viewProjection;
    vec3 forward = normalize(centre - camera.position.xyz);
    vec3 right = normalize(cross(forward, abs(forward.y) < 0.99 ? vec3(0, 1, 0) : vec3(1, 0, 0)));
    vec3 up = cross(right, forward);
    float away = max(length(centre - camera.position.xyz), 1e-6);
    // A disc is looked at once a pixel, in its middle: one smaller than that would be missed.
    // It gets a pixel wide and as much weaker.
    float pixel = 2.0 * abs(dot(vec4(matrix[0][3], matrix[1][3], matrix[2][3], matrix[3][3]), vec4(centre, 1.0))) /
                  max(length(vec3(matrix[0][1], matrix[1][1], matrix[2][1])) * camera.size.y, 1e-12); // metres, there
    if (kind.x != LookSolid && radius < pixel) {
        outColor.a *= radius * radius / (pixel * pixel);
        radius = pixel;
    }
    if (kind.x == LookSolid) {
        float sine = min(radius / away, 0.999);
        corner *= 1.0 / sqrt(1.0 - sine * sine);
    } else if (shown.streak <= 0.0 && (shown.elongation > 1.0 || shown.angle != 0.0)) {
        float angle = shown.angle;
        vec3 turned = right * cos(angle) + up * sin(angle);
        up = up * cos(angle) - right * sin(angle);
        right = turned;
        float narrow = max(1.0 / shown.elongation, min(pixel / radius, 1.0));
        up *= narrow;
        outColor.a /= shown.elongation * narrow;
    } else if (shown.streak > 0.0) { // drawn out along its way across the picture
        vec3 way = (model * vec4(velocity.xyz, 0.0)).xyz * shown.streak;
        way -= forward * dot(way, forward);
        float length_ = length(way);
        if (length_ > 1e-6) {
            right = way / length_ * (1.0 + 0.5 * length_ / radius);
            up = normalize(cross(way, forward));
            outColor.a *= radius / (radius + 0.5 * length_); // the same light over more
        }
    }
    if (kind.x != LookSolid) { // the pixels at its edge as a whole
        corner *= 1.0 + 0.5 * pixel / (radius * vec2(length(right), length(up)));
    }
#endif
    outCorner = corner;
    outCentre = vec4(centre, radius);
    outNext = camera.nextViewProjection * vec4(later, 1.0);
    outWorld = centre + (right * corner.x + up * corner.y) * radius;
    gl_Position = matrix * vec4(outWorld, 1.0);
    gl_Position.xy += pass.jitter * gl_Position.w;
}
