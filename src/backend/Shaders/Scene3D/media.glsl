// What is see-through without a surface of its own as deep samples, set 2. Included
// after scene.glsl.

#include "radiance.glsl"

layout(set = 2, binding = 0, std430) buffer Offsets { uint offsets[]; };
uint pixelIndex() { return uint(gl_FragCoord.y) * uint(camera.size.x) + uint(gl_FragCoord.x); }
#ifdef FX_FILL
struct DeepSample {
    uint rg;
    uint ba;
    float front;
    float back;
};
layout(set = 2, binding = 1, std430) writeonly buffer Samples_ { DeepSample samples[]; };
void putSample(vec4 color, float front, float back) { // premultiplied; back < 0: deep.comp, FX_SCENE
    uint at = atomicAdd(offsets[pixelIndex()], 0xFFFFFFFFu) - 1u;
    if (at < uint(samples.length())) {
        color = storable(color);
        samples[at] = DeepSample(packHalf2x16(color.rg), packHalf2x16(color.ba), front, back);
    }
}
#endif
