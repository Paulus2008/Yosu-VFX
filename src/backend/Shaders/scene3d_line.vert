#version 450
#extension GL_GOOGLE_include_directive : require

// Viewer overlay lines of the 3D render (grid, axes): Scene3D/Render/ViewportOverlay.h.

#include "Scene3D/scene.glsl"

layout(location = 0) in vec3 inPosition;
layout(location = 1) in vec3 inColor;
layout(location = 0) out vec3 color;

void main() {
    color = inColor;
    gl_Position = camera.viewProjection * vec4(inPosition, 1.0);
}
