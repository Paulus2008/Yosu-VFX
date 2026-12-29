// Mattes from a picture (CPU reference: MaskKernels.cpp).
const float MinimumSoftness = 1e-3;

float smoothUnit(float t) {
    t = clamp(t, 0.0, 1.0);
    return t * t * (3.0 - 2.0 * t);
}

// Rec. 709 Cb / Cr of the colour scaled to a maximum of 1.
vec2 keyChroma(vec3 rgb) {
    float scale = 1.0 / max(max(rgb.r, rgb.g), max(rgb.b, 1e-4));
    float luma = dot(rgb, vec3(0.2126, 0.7152, 0.0722));
    return vec2((rgb.b - luma) * scale / 1.8556, (rgb.r - luma) * scale / 1.5748);
}

// Kernel 31: luma or chroma key (parameters: EffectChain.h, Keyer).
vec4 keyMatte(vec4 texel) {
    float m;
    if (parameter(0) > 0.5) {
        float d = length(keyChroma(texel.rgb) - keyChroma(parameterVector(1)));
        m = smoothUnit((d - parameter(4)) / max(parameter(5), MinimumSoftness));
    } else {
        float luma = dot(texel.rgb, parameterVector(1));
        m = smoothUnit((luma - parameter(4)) / max(parameter(5), MinimumSoftness)) *
            (1.0 - smoothUnit((luma - parameter(6)) / max(parameter(7), MinimumSoftness)));
    }
    if (parameter(8) > 0.5) {
        m = 1.0 - m;
    }
    return vec4(m * clamp(texel.a, 0.0, 1.0));
}

// Kernel 32: one axis of an erode (p0 < 0) or dilate (p0 > 0) of the alpha.
vec4 morphology(ivec2 position) {
    float radius = abs(parameter(0));
    bool grow = parameter(0) > 0.0;
    int whole = int(floor(radius));
    ivec2 direction = parameter(1) > 0.5 ? ivec2(0, 1) : ivec2(1, 0);
    ivec2 size = ivec2(pass.width, pass.height);
    float value = clamp(fetch(position).a, 0.0, 1.0);
    float wider = value;
    for (int i = 1; i <= whole + 1; ++i) {
        float a = clamp(fetchBorder(position - direction * i, size).a, 0.0, 1.0);
        float b = clamp(fetchBorder(position + direction * i, size).a, 0.0, 1.0);
        wider = grow ? max(wider, max(a, b)) : min(wider, min(a, b));
        if (i == whole) {
            value = wider;
        }
    }
    return vec4(value + (wider - value) * (radius - float(whole)));
}
