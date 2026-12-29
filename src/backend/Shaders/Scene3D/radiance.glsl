// What a pass writes into a target or sample of halves (at most 65504): room is left
// for a gain or an exposure behind it, and what is not a number becomes black here
// instead of spreading through every filter that touches it.
#ifndef FX_RADIANCE
#define FX_RADIANCE
const float MostRadiance = 32000.0;

vec4 storable(vec4 color) {
    return min(mix(color, vec4(0.0), isnan(color)), vec4(MostRadiance));
}
#endif
