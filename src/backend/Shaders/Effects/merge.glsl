// Merge (CPU reference: Effects/Kernels/MergeKernel.cpp).

float hardLight(float base, float top) {
    return top <= 0.5 ? 2.0 * base * top : 1.0 - 2.0 * (1.0 - base) * (1.0 - top);
}

// W3C soft light; outside 0..1 the background stays.
float softLight(float base, float top) {
    if (base <= 0.0 || base >= 1.0) {
        return base;
    }
    if (top <= 0.5) {
        return base - (1.0 - 2.0 * top) * base * (1.0 - base);
    }
    float lifted = base <= 0.25 ? ((16.0 * base - 12.0) * base + 4.0) * base : sqrt(base);
    return base + (2.0 * top - 1.0) * (lifted - base);
}

// The separable modes on straight colours: a foreground, b background.
float blendStraight(int mode, float a, float b) {
    if (mode == 2) return a + b;
    if (mode == 3) return b - a;
    if (mode == 5) return a + b - a * b;
    if (mode == 12) return hardLight(a, b);
    if (mode == 13) return softLight(b, a);
    if (mode == 14) return hardLight(b, a);
    if (mode == 15) return abs(b) > 1e-6 ? a / b : 0.0;
    return sqrt(a * a + b * b);
}

bool blendsStraight(int mode, bool straightMath) {
    return (mode >= 12 && mode <= 15) ||
           (straightMath && (mode == 2 || mode == 3 || mode == 5 || mode == 16));
}

// Foreground `f` onto background `b`, unclamped, both and the result times alpha.
// W3C form: each layer alone, plus the blend where both are.
vec4 mergePremultiplied(int mode, bool straightMath, vec4 f, vec4 b) {
    float fa = f.a;
    float ba = b.a;
    vec3 rest = b.rgb * (1.0 - fa) + f.rgb * (1.0 - ba);
    vec3 rgb;
    float alpha = fa + ba - fa * ba;
    if (blendsStraight(mode, straightMath)) {
        vec4 foreground = unpremultiplied(f);
        vec4 background = unpremultiplied(b);
        for (int c = 0; c < 3; ++c) {
            rgb[c] = rest[c] + fa * ba * blendStraight(mode, foreground[c], background[c]);
        }
    } else if (mode == 1) {
        rgb = b.rgb + f.rgb * (1.0 - ba);
    } else if (mode == 2) {
        rgb = f.rgb + b.rgb;
    } else if (mode == 3) {
        rgb = b.rgb - f.rgb;
    } else if (mode == 4) {
        rgb = rest + f.rgb * b.rgb;
    } else if (mode == 5) {
        rgb = f.rgb + b.rgb - f.rgb * b.rgb;
    } else if (mode == 6) {
        rgb = rest + abs(f.rgb * ba - b.rgb * fa);
    } else if (mode == 7) {
        rgb = rest + max(f.rgb * ba, b.rgb * fa);
    } else if (mode == 8) {
        rgb = rest + min(f.rgb * ba, b.rgb * fa);
    } else if (mode == 9) {
        rgb = f.rgb * ba;
        alpha = fa * ba;
    } else if (mode == 10) {
        rgb = f.rgb * (1.0 - ba);
        alpha = fa * (1.0 - ba);
    } else if (mode == 11) {
        rgb = f.rgb * ba + b.rgb * (1.0 - fa);
        alpha = ba;
    } else if (mode == 16) {
        rgb = sqrt(f.rgb * f.rgb + b.rgb * b.rgb);
    } else if (mode == 17) {
        rgb = b.rgb * fa;
        alpha = fa * ba;
    } else if (mode == 18) {
        rgb = b.rgb * (1.0 - fa);
        alpha = ba * (1.0 - fa);
    } else {
        rgb = f.rgb + b.rgb * (1.0 - fa);
    }
    return vec4(rgb, alpha);
}

// Kernel 15: foreground A (source) onto background B (top held picture). p2:
// channel mask, p3: straight colour math, p4: keep the background's RGB where
// the result is transparent.
vec4 mergeLayers(ivec2 position) {
    vec4 background = secondTexel(position);
    vec4 b = premultipliedTexel(background);
    float amount = clamp(parameter(1), 0.0, 1.0);
    int channels = int(parameter(2) + 0.5);
    vec4 r = b * (1.0 - amount) + mergePremultiplied(int(parameter(0) + 0.5), parameter(3) > 0.5, premultipliedTexel(fetch(position)), b) * amount;
    for (int c = 0; c < 4; ++c) {
        if (((channels >> c) & 1) == 0) {
            r[c] = b[c];
        }
    }
    if (r.a == 0.0 && parameter(4) > 0.5) {
        return vec4(background.rgb, 0.0);
    }
    return unpremultiplied(r);
}
