// How a particle looks at its age. Included after splats.glsl and a buffer `looks`.

struct Shown {
    int kind;
    vec4 color;       // rgb, opacity
    float own;        // share of that which is its own light
    float radius;     // of the simulation
    float angle;      // of a disc
    float elongation; // of it, 1: round
    float streak;     // seconds of its motion
};

Shown shownOf(Splat splat) {
    // Not the whole record: that would be a copy of its tables.
    vec4 shape = looks[splat.look].shape;
    float t = splat.position.w * float(LookSamples - 1);
    int at = min(int(t), LookSamples - 2);
    vec4 color = mix(looks[splat.look].color[at], looks[splat.look].color[at + 1], t - float(at));
    vec4 form = mix(looks[splat.look].form[at], looks[splat.look].form[at + 1], t - float(at));
    float random = randomOfSplat(splat.sizeSeed);
    vec3 born = unpackUnorm4x8(splat.color).rgb;
    Shown s;
    s.kind = looks[splat.look].kind.x;
    s.color = vec4(color.rgb * mix(vec3(1.0), born * born, form.w), s.kind == LookSolid ? 1.0 : color.a);
    s.own = form.z;
    s.radius = 0.5 * max(form.x * sizeOf(splat.sizeSeed) * (1.0 + shape.x * (2.0 * random - 1.0)), 0.0);
    // Each with an angle and a speed of its own.
    float other = float(hashOf(splat.sizeSeed >> 16u) & 1023u) / 1023.0;
    s.angle = 6.28318530718 * other * step(1.001, shape.z) + form.y * splat.velocity.w * (1.0 + shape.w * (2.0 * random - 1.0));
    s.elongation = max(shape.z, 1.0);
    s.streak = max(shape.y, 0.0);
    return s;
}
