// Which samples of the pixel this fragment of a triangle covers in front of what is
// opaque. Included after fragments.glsl.

#ifdef FX_MULTISAMPLE
// The standard places of the samples, from the middle of the pixel.
const vec2 Places4[4] = vec2[](vec2(-0.125, -0.375), vec2(0.375, -0.125), vec2(-0.375, 0.125), vec2(0.125, 0.375));
const vec2 Places8[8] = vec2[](vec2(0.0625, -0.1875), vec2(-0.0625, 0.1875), vec2(0.3125, 0.0625), vec2(-0.1875, -0.3125),
                               vec2(-0.3125, 0.3125), vec2(-0.4375, -0.0625), vec2(0.1875, 0.4375), vec2(0.4375, -0.4375));
const vec2 Places2[2] = vec2[](vec2(0.25), vec2(-0.25));
vec2 placeOf(int s) { return Samples == 8 ? Places8[s] : Samples == 4 ? Places4[s] : Places2[s]; }

int coveredSamples() {
    vec2 slope = vec2(dFdx(gl_FragCoord.z), dFdy(gl_FragCoord.z));
    ivec2 pixel = ivec2(gl_FragCoord.xy);
    int covered = 0;
    for (int s = 0; s < Samples; ++s) {
        float depth = gl_FragCoord.z + dot(slope, placeOf(s));
        covered |= depth >= texelFetch(opaqueDepth, pixel, s).r ? 1 << s : 0;
    }
    return covered & gl_SampleMaskIn[0];
}
#else
int coveredSamples() { return gl_FragCoord.z >= texelFetch(opaqueDepth, ivec2(gl_FragCoord.xy), 0).r ? 1 : 0; }
#endif
