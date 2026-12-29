#version 450
#extension GL_GOOGLE_include_directive : require

// A picture from one form into another: into the first level of a texture, colours
// premultiplied for the filtering, data (normals, depths) as it is; or a sum of moments
// back to straight alpha.

#include "Scene3D/straight.glsl"

layout(constant_id = 1) const int Form = 1; // 0 as it is, 1 premultiplied, 2 straight
layout(set = 0, binding = 0) uniform sampler2D picture;
layout(location = 0) out vec4 outColor;

void main() {
    vec4 value = texelFetch(picture, ivec2(gl_FragCoord.xy), 0);
    // One broken pixel would spread over all smaller levels.
    value = mix(value, vec4(0.0), bvec4(any(isnan(value)) || any(isinf(value))));
    outColor = Form == 1 ? vec4(value.rgb * value.a, value.a) : Form == 2 ? straightOf(value) : value;
}
