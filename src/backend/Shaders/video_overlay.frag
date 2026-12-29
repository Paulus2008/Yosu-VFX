#version 450
#extension GL_GOOGLE_include_directive : require

// Viewer overlay (VulkanVideoWindow::setOverlay): a premultiplied BGRA
// picture at the window's pixel size, drawn over the video with
// ONE / ONE_MINUS_SRC_ALPHA blending, in the codes of the screen. Interface handles (masks) only: it
// never reaches the frame, the scopes or the export.

layout(location = 0) in vec2 textureCoordinate;
layout(location = 0) out vec4 color;

layout(binding = 0) uniform sampler2D overlayImage;

layout(push_constant) uniform Display { // as in video_viewer.frag
    layout(offset = 64) vec4 mapping[3];
} display;

#include "Signal/transfer.glsl"
#include "Signal/mapping.glsl"

void main() {
    color = texture(overlayImage, textureCoordinate);
    if (color.a > 0.0) {
        color.rgb = interfaceSignal(min(color.rgb / color.a, 1.0), int(display.mapping[1].w)) * color.a;
    }
}
