// A frame with straight alpha, scaled for a screen or a signal without alpha.

// Filtered like textureLod(), but between premultiplied neighbours: what lies in the
// transparent pixels never reaches the edge. Straight alpha again.
vec4 pictureAt(sampler2D frame, vec2 at) {
    vec4 plain = textureLod(frame, at, 0.0);
    if (plain.a >= 1.0) {
        return plain;
    }
    ivec2 last = textureSize(frame, 0) - 1;
    vec2 place = at * vec2(last + 1) - 0.5;
    ivec2 first = ivec2(floor(place));
    vec2 share = place - vec2(first);
    vec4 sum = vec4(0.0);
    for (int corner = 0; corner < 4; ++corner) {
        ivec2 step = ivec2(corner & 1, corner >> 1);
        vec4 texel = texelFetch(frame, clamp(first + step, ivec2(0), last), 0);
        vec2 weight = mix(1.0 - share, share, vec2(step));
        sum += weight.x * weight.y * vec4(texel.rgb * texel.a, texel.a);
    }
    return sum.a > 0.0 ? vec4(sum.rgb / sum.a, sum.a) : vec4(0.0);
}

// Without alpha a picture lies over black: in the working space, like the export
// (video_export.comp) and a layer on the timeline.
vec3 overBlack(vec3 working, float alpha) { return working * clamp(alpha, 0.0, 1.0); }
