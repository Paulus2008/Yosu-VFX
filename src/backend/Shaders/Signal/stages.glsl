// The colour stages of the viewer, sampled from `pipelineLuts` (declared by the
// shader that includes this): each maps its input through a shaper (linear or log2
// domain, see ColorLutShaper) first, so working-space values above 1.0 are not
// clipped. Stage s lies in the depth slices [s * size, (s + 1) * size) of one texture.
// `stage`: mode (0 bypass, 1 linear, 2 log2), minimum, maximum, size.

vec3 shape(vec3 value, vec4 stage) {
    float range = stage.z - stage.y;
    if (stage.x > 1.5) {
        return (log2(max(value, vec3(exp2(stage.y)))) - stage.y) / range;
    }
    return (value - stage.y) / range;
}

vec3 sampleStage(vec3 value, vec4 stage, float layer) {
    if (stage.x < 0.5) {
        return value; // bypass: identity, no clamp
    }
    float size = stage.w;
    // Lattice point i sits at texel centre (i + 0.5) / size; the clamp only
    // applies at the edges of the shaped domain.
    vec3 lattice = clamp(shape(value, stage), 0.0, 1.0) * (size - 1.0) + 0.5;
    vec3 coordinate = vec3(lattice.xy / size, (layer * size + lattice.z) / (2.0 * size));
    return textureLod(pipelineLuts, coordinate, 0.0).rgb;
}
