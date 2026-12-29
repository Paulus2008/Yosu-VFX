// Glow (GlowBuilder; CPU reference: Effects/Kernels/GlowKernels.cpp).

// Kernel 11: the light above the threshold (p0) with a soft knee (p1), on
// the brightest channel or a weighted luminance (p2, weights p3..p5);
// negative values never glow. A curve at p6 shapes the knee: knee * t * f(t)
// instead of knee * t * t. Alpha is kept so the spread stays premultiplied.
// The host holds this pass's input (the original picture) for kernel 12.
vec4 glowExtract(vec4 texel) {
    float threshold = max(parameter(0), 0.0);
    float knee = max(threshold * clamp(parameter(1), 0.0, 1.0), 1e-5);
    vec3 rgb = max(texel.rgb, vec3(0.0));
    float brightness = parameter(2) > 0.5 ? dot(rgb, parameterVector(3))
                                          : max(rgb.r, max(rgb.g, rgb.b));
    float light;
    if (parameter(6) >= 1.0) {
        float t = clamp((brightness - threshold + knee) / (2.0 * knee), 0.0, 1.0);
        light = max(evalCurve(6, t), 0.0) * max(knee * t, brightness - threshold);
    } else {
        float soft = clamp(brightness - threshold + knee, 0.0, 2.0 * knee);
        soft = soft * soft / (4.0 * knee);
        light = max(soft, brightness - threshold);
    }
    return vec4(rgb * (light / max(brightness, 1e-5)), texel.a);
}

// Kernel 12: the spread light (source) added to the held original
// (`secondImage`), premultiplied and unclamped. Parameters: intensity, tint
// r g b, mask mode (0 none, 1 alpha, 2 inverted alpha), mask influence,
// glow only. The light also covers transparent areas (coverage = brightest
// light channel, at most 1).
vec4 glowComposite(ivec2 position) {
    vec4 glow = fetch(position);
    vec4 original = secondTexel(position);
    int maskMode = int(parameter(4) + 0.5);
    float mask = 1.0;
    if (maskMode == 1) {
        mask = original.a;
    } else if (maskMode == 2) {
        mask = 1.0 - original.a;
    }
    float factor = 1.0 - clamp(parameter(5), 0.0, 1.0) * (1.0 - mask);
    float scale = glow.a * parameter(0) * factor;
    vec3 light = max(glow.rgb, vec3(0.0)) * scale * parameterVector(1);
    float coverage = clamp(max(light.r, max(light.g, light.b)), 0.0, 1.0);
    float base = parameter(6) > 0.5 ? 0.0 : original.a;
    float alpha = base + (1.0 - base) * coverage;
    vec3 sum = original.rgb * base + light;
    return vec4(alpha > 0.0 ? sum / alpha : vec3(0.0), alpha);
}

// Kernel 26: the next pyramid level (half the size), binomial 4 x 4. The
// host appends the size of the source (p0, p1).
vec4 glowDown(ivec2 position) {
    const float weights[4] = float[4](0.125, 0.375, 0.375, 0.125);
    ivec2 size = ivec2(parameter(0), parameter(1));
    vec4 sum = vec4(0.0);
    for (int j = 0; j < 4; ++j) {
        for (int i = 0; i < 4; ++i) {
            sum += premultipliedTexel(fetchBorder(2 * position - 1 + ivec2(i, j), size)) *
                   (weights[i] * weights[j]);
        }
    }
    return unpremultiplied(sum);
}

vec3 splineWeights(float d) {
    return vec3(0.5 * (0.5 - d) * (0.5 - d), 0.75 - d * d, 0.5 * (0.5 + d) * (0.5 + d));
}

// Kernel 27: the coarser level (source, size p2, p3) enlarged with a
// quadratic B-spline * p1, plus the held level * p0.
vec4 glowUp(ivec2 position) {
    ivec2 size = ivec2(parameter(2), parameter(3));
    vec2 p = (vec2(position) + 0.5) * 0.5 - 0.5;
    vec2 centre = floor(p + 0.5);
    vec3 wx = splineWeights(p.x - centre.x);
    vec3 wy = splineWeights(p.y - centre.y);
    vec4 sum = vec4(0.0);
    for (int j = 0; j < 3; ++j) {
        for (int i = 0; i < 3; ++i) {
            sum += premultipliedTexel(fetchBorder(ivec2(centre) - 1 + ivec2(i, j), size)) *
                   (wx[i] * wy[j] * parameter(1));
        }
    }
    sum += premultipliedTexel(secondTexel(position)) * parameter(0);
    return unpremultiplied(sum);
}

vec4 aberrationSample(ivec2 position, float scale) {
    ivec2 size = ivec2(pass.width, pass.height);
    vec2 centre = 0.5 * vec2(size);
    vec2 index = (vec2(position) + 0.5 - centre) * scale + centre - 0.5;
    vec2 first = floor(index);
    vec2 t = index - first;
    ivec2 q = ivec2(first);
    vec4 a = premultipliedTexel(fetch(q));
    vec4 b = premultipliedTexel(fetch(q + ivec2(1, 0)));
    vec4 c = premultipliedTexel(fetch(q + ivec2(0, 1)));
    vec4 d = premultipliedTexel(fetch(q + ivec2(1, 1)));
    vec4 top = a + (b - a) * t.x;
    vec4 bottom = c + (d - c) * t.x;
    return top + (bottom - top) * t.y;
}

// Kernel 28: lateral chromatic aberration (p0) of the light. Beyond the frame it goes on as at its edge, or that
// would be without blue.
vec4 glowAberration(ivec2 position) {
    vec4 red = aberrationSample(position, 1.0 - parameter(0));
    vec4 green = premultipliedTexel(fetch(position));
    vec4 blue = aberrationSample(position, 1.0 + parameter(0));
    return unpremultiplied(vec4(red.r, green.g, blue.b, max(red.a, max(green.a, blue.a))));
}
