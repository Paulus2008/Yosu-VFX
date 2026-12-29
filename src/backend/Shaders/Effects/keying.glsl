// Keying (KeyingBuilder; CPU reference: Effects/Kernels/KeyingKernels.cpp).
// Parameters: EffectChain.h.
const float KeyTiny = 1e-5;

float rec709Luma(vec3 c) {
    return dot(c, vec3(0.2126, 0.7152, 0.0722));
}

// Channels of a screen colour (0 green, 1 blue, 2 red): own, first, second.
ivec3 screenChannels(float index) {
    int i = int(index + 0.5);
    return i <= 0 ? ivec3(1, 0, 2) : i == 1 ? ivec3(2, 0, 1) : ivec3(0, 1, 2);
}

float keyLevels(float value, float low, float high) {
    return clamp((value - low) / max(high - low, 1e-4), 0.0, 1.0);
}

vec4 screenMatte(vec4 c) {
    ivec3 s = screenChannels(parameter(0));
    float excess = (c[s.x] - max(c[s.y], c[s.z])) / max(c[s.x], 1e-4);
    return vec4(smoothUnit((excess - parameter(1)) / max(parameter(2), 1e-3)) * clamp(c.a, 0.0, 1.0));
}

float screenDifference(vec4 c, ivec3 s) {
    return c[s.x] - (c[s.y] * parameter(1) + c[s.z] * parameter(2));
}

vec4 imageKey(vec4 plate, vec4 picture) {
    ivec3 s = screenChannels(parameter(0));
    float full = screenDifference(plate, s);
    float alpha = plate.a > 0.0 && full > KeyTiny
        ? 1.0 - clamp(screenDifference(picture, s) / full, 0.0, 1.0) : 1.0;
    return vec4(picture.rgb, keyLevels(alpha, parameter(3), parameter(4)) * picture.a);
}

// One pyramid level down (the host appends the source size: p1, p2).
vec4 fillDown(ivec2 position) {
    bool plain = parameter(0) > 0.5;
    ivec2 size = ivec2(parameter(1), parameter(2));
    vec4 sum = vec4(0.0);
    for (int j = 0; j < 2; ++j) {
        for (int i = 0; i < 2; ++i) {
            ivec2 at = 2 * position + ivec2(i, j);
            sum += plain ? sourceTexel(min(at, size - 1)) * 0.25
                         : premultipliedTexel(fetchBorder(at, size));
        }
    }
    return plain ? sum : vec4(unpremultiplied(sum).rgb, min(sum.a, 1.0));
}

// Bilinear sample of the smaller source, clamped to its edge.
vec4 levelSample(vec2 p, ivec2 size, bool premultiply) {
    vec2 base = floor(p);
    vec2 w = p - base;
    vec4 sum = vec4(0.0);
    for (int j = 0; j < 2; ++j) {
        for (int i = 0; i < 2; ++i) {
            vec4 texel = sourceTexel(clamp(ivec2(base) + ivec2(i, j), ivec2(0), size - 1));
            sum += (premultiply ? premultipliedTexel(texel) : texel) *
                   ((i == 1 ? w.x : 1.0 - w.x) * (j == 1 ? w.y : 1.0 - w.y));
        }
    }
    return sum;
}

vec4 fillUp(ivec2 position) {
    vec4 below = levelSample((vec2(position) + 0.5) * 0.5 - 0.5, ivec2(parameter(0), parameter(1)), true);
    vec4 known = secondTexel(position);
    float weight = clamp(known.a, 0.0, 1.0);
    return unpremultiplied(vec4(known.rgb, 1.0) * weight + below * (1.0 - weight));
}

vec4 edgeExtend(vec4 fill, vec4 picture) {
    float w = (1.0 - keyLevels(picture.a, parameter(0), parameter(1))) * parameter(2) * clamp(fill.a, 0.0, 1.0);
    return vec4(picture.rgb + (fill.rgb - picture.rgb) * w, picture.a);
}

vec4 unmixForeground(vec4 plate, vec4 extended, vec4 keyed) {
    float alpha = clamp(keyed.a, 0.0, 1.0);
    if (alpha >= 1.0) {
        return keyed;
    }
    int method = int(parameter(1) + 0.5);
    float trust = method == 1 ? 1.0 : method == 2 ? 0.0 : smoothUnit(alpha / max(parameter(0), 1e-3));
    if (alpha <= KeyTiny || plate.a <= 0.0) {
        trust = 0.0;
    }
    vec3 closed = max((keyed.rgb - (1.0 - alpha) * plate.rgb) / max(alpha, KeyTiny), vec3(0.0));
    return vec4(extended.rgb + (closed - extended.rgb) * trust, keyed.a);
}

// Guided filter, step 1: alpha = a . rgb + b per window (He et al.).
vec4 guidedSolve(ivec2 position) {
    int radius = int(parameter(0));
    vec4 origin = fetch(position);
    vec4 mean = vec4(0.0);
    vec3 crossed = vec3(0.0);
    vec3 squares = vec3(0.0); // rr gg bb
    vec3 mixed = vec3(0.0);   // rg rb gb
    for (int j = -radius; j <= radius; ++j) {
        for (int i = -radius; i <= radius; ++i) {
            vec4 c = fetch(position + ivec2(i, j)) - origin;
            mean += c;
            crossed += c.rgb * c.a;
            squares += c.rgb * c.rgb;
            mixed += vec3(c.r * c.g, c.r * c.b, c.g * c.b);
        }
    }
    float n = 1.0 / float((2 * radius + 1) * (2 * radius + 1));
    mean *= n;
    vec3 s = squares * n - mean.rgb * mean.rgb + max(parameter(1), 1e-7);
    vec3 m = mixed * n - vec3(mean.r * mean.g, mean.r * mean.b, mean.g * mean.b);
    vec3 d = crossed * n - mean.rgb * mean.a;
    vec3 row0 = vec3(s.g * s.b - m.z * m.z, m.y * m.z - m.x * s.b, m.x * m.z - m.y * s.g);
    vec3 row1 = vec3(row0.y, s.r * s.b - m.y * m.y, m.y * m.x - s.r * m.z);
    vec3 row2 = vec3(row0.z, row1.z, s.r * s.g - m.x * m.x);
    float inverse = 1.0 / max(dot(vec3(s.r, m.x, m.y), row0), 1e-24);
    vec3 a = vec3(dot(row0, d), dot(row1, d), dot(row2, d)) * inverse;
    return vec4(a, origin.a + mean.a - dot(a, origin.rgb + mean.rgb));
}

vec4 guidedMean(ivec2 position) {
    int radius = int(parameter(0));
    vec4 sum = vec4(0.0);
    for (int j = -radius; j <= radius; ++j) {
        for (int i = -radius; i <= radius; ++i) {
            sum += fetch(position + ivec2(i, j));
        }
    }
    return sum / float((2 * radius + 1) * (2 * radius + 1));
}

// Step 3: the models at full size (the host appends their size: p3, p4).
vec4 guidedApply(ivec2 position) {
    vec4 model = levelSample((vec2(position) + 0.5) / parameter(2) - 0.5,
                             ivec2(parameter(3), parameter(4)), false);
    vec4 picture = thirdTexel(position);
    float alpha = clamp(dot(model.rgb, picture.rgb) + model.a, 0.0, 1.0);
    if (parameter(0) > 0.5) {
        vec4 range = secondTexel(position);
        alpha = range.r >= 0.999 ? 1.0 : range.g <= 0.001 ? 0.0 : alpha;
    }
    return vec4(picture.rgb, picture.a + (alpha - picture.a) * parameter(1));
}

vec4 matteRange(ivec2 position) {
    int radius = int(parameter(0));
    bool vertical = parameter(1) > 0.5;
    ivec2 axis = vertical ? ivec2(0, 1) : ivec2(1, 0);
    vec2 range = vec2(1.0, 0.0);
    for (int i = -radius; i <= radius; ++i) {
        vec4 t = fetch(position + axis * i);
        vec2 value = vertical ? t.rg : vec2(clamp(t.a, 0.0, 1.0));
        range = vec2(min(range.x, value.x), max(range.y, value.y));
    }
    return vec4(range, 0.0, 1.0);
}

vec4 despill(vec4 c) {
    ivec3 s = screenChannels(parameter(0));
    int algorithm = int(parameter(1) + 0.5);
    float key = c[s.x];
    float a = c[s.y];
    float b = c[s.z];
    vec3 result = c.rgb;
    if (algorithm == 5) {
        float excess = max(key - max(a, b) * parameter(3), 0.0) * parameter(2);
        float lean = clamp((a - b) / max(key - min(a, b), KeyTiny), -1.0, 1.0);
        result[s.y] = a + excess * (0.5 + 0.5 * lean);
        result[s.z] = b + excess * (0.5 - 0.5 * lean);
        result[s.x] = key + (min(key, max(result[s.y], result[s.z])) - key) * parameter(2);
    } else {
        float limit = 0.5 * (a + b);
        if (algorithm == 1) {
            limit = max(a, b);
        } else if (algorithm >= 2 && algorithm - 2 != s.x) {
            limit = c[algorithm - 2];
        }
        result[s.x] = key - max(key - limit * parameter(3), 0.0) * parameter(2);
    }
    return vec4(result + (rec709Luma(c.rgb) - rec709Luma(result)) * parameter(4), c.a);
}

vec4 additiveKey(vec4 plate, vec4 picture, vec4 background) {
    if (plate.a <= 0.0) {
        return background;
    }
    vec3 d = picture.rgb - plate.rgb;
    vec3 detail = max(abs(d) - parameter(2), vec3(0.0));
    vec3 light = mix(vec3(0.0), detail, greaterThan(d, vec3(0.0)));
    vec3 shade = mix(vec3(1.0), clamp((plate.rgb - detail) / max(plate.rgb, vec3(KeyTiny)), vec3(0.0), vec3(1.0)),
                     lessThan(d, vec3(0.0)));
    float greyLight = rec709Luma(light);
    float greyShade = rec709Luma(shade);
    vec3 multiply = greyShade + (shade - greyShade) * parameter(3);
    vec3 plus = greyLight + (light - greyLight) * parameter(3);
    return vec4(background.rgb * (1.0 + (multiply - 1.0) * parameter(1)) + plus * parameter(0), background.a);
}

vec4 matteCombine(vec4 matte, vec4 keyed) {
    int mode = int(parameter(0) + 0.5); // MatteInput
    float m = clamp(matte.a, 0.0, 1.0);
    float alpha = mode <= 1 ? max(keyed.a, m) : mode == 2 ? keyed.a * (1.0 - m)
                : mode == 3 ? m : matte.a > 0.0 ? clamp(matte.r, 0.0, 1.0) : keyed.a;
    return parameter(1) > 0.5 ? vec4(alpha) : vec4(keyed.rgb, alpha);
}

float screenExcess(vec4 c, ivec3 s) {
    return (c[s.x] - max(c[s.y], c[s.z])) / max(c[s.x], 1e-4);
}

vec4 plateJoin(vec4 plate, vec4 known) {
    ivec3 s = screenChannels(parameter(0));
    float cleaner = (screenExcess(plate, s) - screenExcess(known, s)) / max(parameter(1), 1e-3) - 1.0;
    float other = clamp(plate.a, 0.0, 1.0);
    float own = clamp(known.a, 0.0, 1.0) * (1.0 - (other > 0.0 ? smoothUnit(cleaner) : 0.0));
    float alpha = own + other * (1.0 - own);
    return alpha > 0.0 ? vec4((known.rgb * own + plate.rgb * (other * (1.0 - own))) / alpha, alpha) : vec4(0.0);
}

// Every tile copies the noise of one piece of known screen.
vec4 plateGrain(ivec2 position) {
    const int Tile = 32;
    vec4 plate = fetch(position);
    float missing = parameter(0) * (1.0 - clamp(secondTexel(position).a, 0.0, 1.0));
    ivec2 span = ivec2(pass.width, pass.height) - Tile - 2;
    if (missing <= 0.0 || span.x <= 0 || span.y <= 0) {
        return plate;
    }
    uvec2 index = uvec2(position / Tile);
    uint tile = (index.x * 73856093u) ^ (index.y * 19349663u);
    for (uint i = 0u; i < 16u; ++i) {
        uint place = hash(tile ^ ((i + 1u) * 83492791u));
        ivec2 from = 1 + ivec2(uvec2(place & 0xFFFFu, place >> 16u) % uvec2(span)) + position % Tile;
        vec3 mean = vec3(0.0);
        float solid = 1.0;
        for (int j = -1; j <= 1; ++j) {
            for (int k = -1; k <= 1; ++k) {
                vec4 t = secondTexel(from + ivec2(k, j));
                solid = min(solid, t.a);
                mean += t.rgb * (1.0 / 9.0);
            }
        }
        if (solid >= 0.999) {
            plate.rgb += (secondTexel(from).rgb - mean) * 1.0606602 * missing;
            break;
        }
    }
    return plate;
}

// --- Kernels 86, 87: LightWrap, EdgeMix (KeyingKernels.cpp) ------------------------

vec4 lightWrap(ivec2 position) {
    vec4 behind = secondTexel(position);
    vec4 picture = thirdTexel(position);
    float edge = clamp(2.0 * (1.0 - fetch(position).a), 0.0, 1.0) * parameter(0);
    vec3 light = max(behind.rgb * behind.a, vec3(0.0));
    float brightness = dot(behind.rgb, vec3(0.2126, 0.7152, 0.0722)) * behind.a;
    float threshold = parameter(1);
    float share = threshold <= 0.0 ? 1.0 : brightness > threshold ? (brightness - threshold) / brightness : 0.0;
    vec3 room = parameter(2) > 0.5 ? 1.0 - clamp(picture.rgb, 0.0, 1.0) : vec3(1.0);
    return vec4(picture.rgb + light * share * edge * room, picture.a);
}

vec4 edgeMix(ivec2 position) {
    vec4 blurred = fetch(position);
    float a = clamp(blurred.a, 0.0, 1.0);
    float share = clamp(4.0 * a * (1.0 - a), 0.0, 1.0) * parameter(0);
    vec4 from = premultipliedTexel(secondTexel(position));
    return unpremultiplied(from + (premultipliedTexel(blurred) - from) * share);
}

vec4 keying(ivec2 position) {
    switch (pass.kernel) {
    case 36: return screenMatte(fetch(position));
    case 37: {
        vec4 c = fetch(position);
        return vec4(c.rgb, keyLevels(c.a, parameter(0), parameter(1)));
    }
    case 38: return imageKey(fetch(position), secondTexel(position));
    case 39: return fillDown(position);
    case 40: return fillUp(position);
    case 41: return edgeExtend(fetch(position), secondTexel(position));
    case 42:
        return unmixForeground(secondTexel(position), fetch(position),
                               thirdTexel(position));
    case 43: return guidedSolve(position);
    case 44: return guidedMean(position);
    case 45: return guidedApply(position);
    case 46: return matteRange(position);
    case 47: return despill(fetch(position));
    case 48:
        return additiveKey(fetch(position), secondTexel(position),
                           thirdTexel(position));
    case 49: return parameter(0) > 0.5 ? unpremultiplied(fetch(position)) : premultipliedTexel(fetch(position));
    case 51: return plateJoin(fetch(position), secondTexel(position));
    case 52: return plateGrain(position);
    default: return matteCombine(fetch(position), secondTexel(position));
    }
}
