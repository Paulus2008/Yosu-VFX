#version 450
#extension GL_GOOGLE_include_directive : require

// Display stage of the viewer. The colour pipeline runs in this order:
//
//   converted frame (input encoding, float, unclamped)
//     -> stage 0: input -> working colour space   (shaped 3D LUT)
//     -> stage 1: working -> display/view         (shaped 3D LUT)
//     -> the codes the screen takes               (Signal/mapping.glsl)
//     -> channel view (RGB / A / R / G / B, alpha over checkerboard)
//
// RGB lies over black, multiplied in the working space (Signal/picture.glsl); R, G and
// B alone are the stored values.
//
// Working-space effects run before this shader as compute passes
// (working_effects.comp, run by the upload worker): such frames arrive in
// the working space and the host bypasses stage 0 for them.
//
// A bypassed stage is skipped entirely (Signal/stages.glsl).
layout(set = 0, binding = 0) uniform sampler2D videoFrame;
layout(set = 0, binding = 1) uniform sampler3D pipelineLuts;
layout(location = 0) in vec2 textureCoordinate;
layout(location = 0) out vec4 fragmentColor;

layout(push_constant) uniform Display {
    vec4 toWorking; // mode (0 bypass, 1 linear, 2 log2), minimum, maximum, size
    vec4 toOutput;
    ivec4 view;     // channel (0 RGB, 1 A, 2 R, 3 G, 4 B), checkerboard, cell px
    vec4 viewport;  // x, y origin of the picture in framebuffer pixels; peaks (mapping.glsl)
    vec4 mapping[3];
} display;

#include "Signal/stages.glsl"
#include "Signal/picture.glsl"
#include "Signal/transfer.glsl"
#include "Signal/mapping.glsl"

void main() {
    vec4 source = pictureAt(videoFrame, textureCoordinate);
    vec3 working = sampleStage(source.rgb, display.toWorking, 0.0);
    if (display.view.x == 0 && display.view.y == 0) {
        working = overBlack(working, source.a);
    }
    vec3 shown = mapSignal(sampleStage(working, display.toOutput, 1.0), display.mapping, display.viewport.zw);
    int screen = int(display.mapping[1].w);

    int channel = display.view.x;
    if (channel == 1) {
        shown = interfaceSignal(vec3(source.a), screen);
    } else if (channel == 2) {
        shown = vec3(shown.r);
    } else if (channel == 3) {
        shown = vec3(shown.g);
    } else if (channel == 4) {
        shown = vec3(shown.b);
    }
    if (channel == 0 && display.view.y != 0) {
        // Straight alpha over a grey checkerboard (in display space).
        ivec2 cell = ivec2(floor((gl_FragCoord.xy - display.viewport.xy) /
                                 float(max(display.view.z, 1))));
        float checker = ((cell.x + cell.y) & 1) == 0 ? 0.42 : 0.62;
        shown = mix(interfaceSignal(vec3(checker), screen), clamp(shown, 0.0, 1.0), clamp(source.a, 0.0, 1.0));
    }
    fragmentColor = vec4(shown, 1.0);
}
