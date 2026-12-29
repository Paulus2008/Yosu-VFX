// Kernels 69..77: dense motion between two pictures (layout and method:
// Kernels/OpticalFlow.h, CPU reference: OpticalFlow.cpp). The size of a picture
// that is read at another size comes after the parameters.

const float FlowContrastFloor = 0.02;
const float FlowSlopeFloor = 0.1;
const float FlowDataEpsilon = 0.3;
const float FlowSmoothEpsilon = 0.05;
const float FlowSmoothWeight = 0.15;

float flowBrightness(vec4 value) {
    return sqrt(max(dot(value.rgb, vec3(0.3, 0.5, 0.2)) * value.a, 0.0));
}

vec4 flowPair(ivec2 position) {
    return vec4(flowBrightness(secondTexel(position)), flowBrightness(sourceTexel(position)), 0.0, 1.0);
}

vec4 flowDown(ivec2 position) {
    const float weights[4] = float[4](0.125, 0.375, 0.375, 0.125);
    ivec2 last = ivec2(parameter(0), parameter(1)) - 1;
    vec4 sum = vec4(0.0);
    for (int j = 0; j < 4; ++j) {
        for (int i = 0; i < 4; ++i) {
            sum += weights[i] * weights[j] * sourceTexel(clamp(2 * position - 1 + ivec2(i, j), ivec2(0), last));
        }
    }
    return sum;
}

vec4 flowFeatures(ivec2 position) {
    const float weights[5] = float[5](0.0625, 0.25, 0.375, 0.25, 0.0625);
    vec2 middle = fetch(position).rg;
    vec2 mean = vec2(0.0); // from here on: differences to the middle, which round less
    vec2 square = vec2(0.0);
    for (int j = 0; j < 5; ++j) {
        for (int i = 0; i < 5; ++i) {
            vec2 texel = fetch(position - 2 + ivec2(i, j)).rg - middle;
            mean += weights[i] * weights[j] * texel;
            square += weights[i] * weights[j] * texel * texel;
        }
    }
    vec2 variance = max(square - mean * mean, vec2(0.0));
    vec2 feature = -mean / sqrt(variance + FlowContrastFloor * FlowContrastFloor);
    vec2 slopeX = 0.5 * (fetch(position + ivec2(1, 0)).rg - fetch(position - ivec2(1, 0)).rg);
    vec2 slopeY = 0.5 * (fetch(position + ivec2(0, 1)).rg - fetch(position - ivec2(0, 1)).rg);
    return vec4(feature, max(exp(-8.0 * sqrt(slopeX * slopeX + slopeY * slopeY)), vec2(0.1)));
}

// The current picture, of `size`, between its pixels.
vec4 flowState(vec2 at, ivec2 size) {
    vec2 base = floor(at);
    vec2 t = at - base;
    ivec2 first = ivec2(base);
    ivec2 last = size - 1;
    ivec2 low = clamp(first, ivec2(0), last);
    ivec2 high = clamp(first + 1, ivec2(0), last);
    return mix(mix(sourceTexel(low), sourceTexel(ivec2(high.x, low.y)), t.x),
               mix(sourceTexel(ivec2(low.x, high.y)), sourceTexel(high), t.x), t.y);
}

vec4 flowUp(ivec2 position) {
    vec2 size = vec2(parameter(0), parameter(1));
    vec2 scale = size / vec2(pass.width, pass.height);
    return flowState((vec2(position) + 0.5) * scale - 0.5, ivec2(size)) / scale.xyxy;
}

void flowOrder(inout vec4 a, inout vec4 b) {
    vec4 low = min(a, b);
    b = max(a, b);
    a = low;
}

vec4 flowMedian(ivec2 position) {
    vec4 v[9];
    for (int i = 0; i < 9; ++i) {
        v[i] = fetch(position + ivec2(i % 3 - 1, i / 3 - 1));
    }
    flowOrder(v[1], v[2]); flowOrder(v[4], v[5]); flowOrder(v[7], v[8]);
    flowOrder(v[0], v[1]); flowOrder(v[3], v[4]); flowOrder(v[6], v[7]);
    flowOrder(v[1], v[2]); flowOrder(v[4], v[5]); flowOrder(v[7], v[8]);
    flowOrder(v[0], v[3]); flowOrder(v[5], v[8]); flowOrder(v[4], v[7]);
    flowOrder(v[3], v[6]); flowOrder(v[1], v[4]); flowOrder(v[2], v[5]);
    flowOrder(v[4], v[7]); flowOrder(v[4], v[2]); flowOrder(v[6], v[4]);
    flowOrder(v[4], v[2]);
    return v[4];
}

float flowFeature(ivec2 position, int which) {
    return secondTexel(clamp(position, ivec2(0), ivec2(pass.width, pass.height) - 1))[which];
}

vec4 flowData(ivec2 position) {
    int own = parameter(0) > 0.5 ? 1 : 0;
    int other = 1 - own;
    vec4 state = sourceTexel(position);
    vec2 u = own == 0 ? state.xy : state.zw;
    float hold = secondTexel(position)[2 + own];
    vec2 to = vec2(position) + u;
    if (!(all(greaterThan(to, vec2(-0.5))) && all(lessThan(to, vec2(pass.width, pass.height) - 0.5)))) {
        return vec4(0.0, 0.0, 0.0, hold);
    }
    // 4 x 4 pixels without the corners: the value and both slopes between pixels.
    vec2 base = floor(to);
    vec2 t = to - base;
    ivec2 first = ivec2(base);
    float c[12];
    const ivec2 places[12] = ivec2[12](ivec2(0, 0), ivec2(1, 0), ivec2(0, 1), ivec2(1, 1), ivec2(-1, 0), ivec2(-1, 1),
                                       ivec2(2, 0), ivec2(2, 1), ivec2(0, -1), ivec2(1, -1), ivec2(0, 2), ivec2(1, 2));
    for (int i = 0; i < 12; ++i) {
        c[i] = flowFeature(first + places[i], other);
    }
    float there = mix(mix(c[0], c[1], t.x), mix(c[2], c[3], t.x), t.y);
    float right = mix(mix(c[1], c[6], t.x), mix(c[3], c[7], t.x), t.y);
    float left = mix(mix(c[4], c[0], t.x), mix(c[5], c[2], t.x), t.y);
    float below = mix(mix(c[2], c[3], t.x), mix(c[10], c[11], t.x), t.y);
    float above = mix(mix(c[8], c[9], t.x), mix(c[0], c[1], t.x), t.y);
    vec2 slope = 0.25 * vec2(flowFeature(position + ivec2(1, 0), own) - flowFeature(position - ivec2(1, 0), own) + right - left,
                             flowFeature(position + ivec2(0, 1), own) - flowFeature(position - ivec2(0, 1), own) + below - above);
    float change = there - secondTexel(position)[own];
    float scale = 1.0 / sqrt(dot(slope, slope) + FlowSlopeFloor * FlowSlopeFloor);
    slope *= scale;
    return vec4(slope, change * scale - dot(slope, u), hold);
}

// One Jacobi step of one way; `sum`: the neighbours by weight, and the weights.
vec2 flowSolved(vec2 u, vec4 d, vec3 sum) {
    sum = FlowSmoothWeight * parameter(0) * sum + 1e-6 * vec3(u, 1.0);
    float rest = dot(d.xy, u) + d.z;
    float robust = 1.0 / sqrt(rest * rest + FlowDataEpsilon * FlowDataEpsilon);
    float a = sum.z + robust * d.x * d.x;
    float b = robust * d.x * d.y;
    float e = sum.z + robust * d.y * d.y;
    vec2 side = sum.xy - robust * d.xy * d.z;
    return vec2(e * side.x - b * side.y, a * side.y - b * side.x) / (a * e - b * b);
}

vec4 flowRelax(ivec2 position) {
    vec4 state = sourceTexel(position);
    vec4 there = secondTexel(position);
    vec4 back = thirdTexel(position);
    vec3 sumThere = vec3(0.0);
    vec3 sumBack = vec3(0.0);
    ivec2 last = ivec2(pass.width, pass.height) - 1;
    for (int i = 0; i < 9; ++i) {
        ivec2 step = ivec2(i % 3 - 1, i / 3 - 1);
        ivec2 at = position + step;
        if (i == 4 || any(lessThan(at, ivec2(0))) || any(greaterThan(at, last))) {
            continue;
        }
        vec4 n = sourceTexel(at);
        vec4 jump = n - state;
        vec2 hold = min(vec2(there.w, back.w), vec2(secondTexel(at).w, thirdTexel(at).w));
        vec2 weight = (step.x != 0 && step.y != 0 ? 0.5 : 1.0) * hold *
                      inversesqrt(vec2(dot(jump.xy, jump.xy), dot(jump.zw, jump.zw)) + FlowSmoothEpsilon * FlowSmoothEpsilon);
        sumThere += weight.x * vec3(n.xy, 1.0);
        sumBack += weight.y * vec3(n.zw, 1.0);
    }
    return vec4(flowSolved(state.xy, there, sumThere), flowSolved(state.zw, back, sumBack));
}

// --- The state in pixels of the picture that is written; `first`: the parameter
// with its size.

vec2 flowAt(int way, vec2 at, int first) {
    vec2 size = vec2(parameter(first), parameter(first + 1));
    vec2 scale = size / vec2(pass.width, pass.height);
    vec4 value = flowState((at + 0.5) * scale - 0.5, ivec2(size));
    return (way == 0 ? value.xy : value.zw) / scale;
}

float flowHidden(int way, vec2 at, vec2 u, float threshold, int first) {
    vec2 there = at + u;
    if (!(all(greaterThan(there, vec2(-1.0))) && all(lessThan(there, vec2(pass.width, pass.height))))) {
        return 1.0;
    }
    vec2 v = flowAt(1 - way, there, first);
    float t = clamp(length(u + v) - threshold, 0.0, 1.0);
    return t * t * (3.0 - 2.0 * t);
}

vec4 flowLayer(ivec2 position) {
    vec2 at = vec2(position);
    vec2 u = flowAt(0, at, 2);
    vec2 v = flowAt(1, at, 2);
    if (parameter(0) > 1.5) {
        return vec4(flowHidden(0, at, u, parameter(1), 2), flowHidden(1, at, v, parameter(1), 2), 0.0, 1.0);
    }
    vec2 shown = parameter(0) > 0.5 ? v : u;
    return vec4(shown.x, -shown.y, 0.0, 1.0);
}

vec4 flowCubicWeights(float t) {
    return vec4(t * (-0.5 + t * (1.0 - 0.5 * t)), 1.0 + t * t * (-2.5 + 1.5 * t),
                t * (0.5 + t * (2.0 - 1.5 * t)), t * t * (-0.5 + 0.5 * t));
}

// Picture A (0, the third image) or B between its pixels, premultiplied.
vec4 flowPicture(int which, vec2 at) {
    vec2 base = floor(at);
    vec4 wx = flowCubicWeights(at.x - base.x);
    vec4 wy = flowCubicWeights(at.y - base.y);
    ivec2 last = ivec2(pass.width, pass.height) - 1;
    vec4 sum = vec4(0.0);
    for (int j = 0; j < 4; ++j) {
        for (int i = 0; i < 4; ++i) {
            ivec2 texel = clamp(ivec2(base) - 1 + ivec2(i, j), ivec2(0), last);
            sum += wx[i] * wy[j] * premultipliedTexel(which == 0 ? thirdTexel(texel) : secondTexel(texel));
        }
    }
    sum.a = clamp(sum.a, 0.0, 1.0);
    return sum;
}

// The pixel of picture `way` that is at `position` after `part` of its motion,
// and how far off that is.
vec3 flowOrigin(int way, vec2 position, float part) {
    vec3 best = vec3(0.0, 0.0, 1e30);
    for (int seed = 0; seed < 2; ++seed) {
        vec2 u = seed == 0 ? flowAt(way, position, 4) : -flowAt(1 - way, position, 4);
        vec2 at = position - part * u;
        for (int i = 0; i < 3; ++i) {
            vec2 next = position - part * flowAt(way, at, 4);
            float off = length(next - at);
            if (off < best.z) {
                best = vec3(at, off);
            }
            at = next;
        }
    }
    return best;
}

vec4 flowBlend(ivec2 position) {
    float time = parameter(0);
    vec4 sum = vec4(0.0);
    vec4 alone = vec4(0.0);
    float seen = 0.0;
    float single = 0.0;
    float trust = 0.0;
    float found = 0.0;
    float apart = 0.0;
    for (int way = 0; way < 2; ++way) {
        float part = way == 0 ? time : 1.0 - time;
        vec3 origin = flowOrigin(way, vec2(position), part);
        float meets = exp(-origin.z * origin.z);
        vec2 u = flowAt(way, origin.xy, 4);
        float both = meets * (1.0 - flowHidden(way, origin.xy, u, parameter(1), 4));
        vec4 own = flowPicture(way, origin.xy);
        vec4 other = flowPicture(1 - way, origin.xy + u);
        float only = (meets + 1e-3) * (1.0 - part);
        float weight = both * (1.0 - part) + 1e-6;
        sum += weight * (own + (other - own) * part);
        alone += only * own;
        vec4 change = abs(own - other) / (0.1 + abs(own) + abs(other));
        apart += weight * max(max(change.r, change.g), max(change.b, change.a));
        seen += weight;
        single += only;
        trust = max(trust, both);
        found = max(found, meets);
    }
    float known = clamp(2.0 * trust, 0.0, 1.0);
    vec4 result = known * sum / seen + (1.0 - known) * alone / max(single, 1e-9);
    // Wrong: the pictures do not agree along the motion, nothing arrives here, or
    // the ways back fail all around (a cut, not the hem of something that passes).
    float lost = 0.0;
    if (known < 1.0) {
        const vec2 ring[8] = vec2[8](vec2(1.0, 0.0), vec2(0.7, 0.7), vec2(0.0, 1.0), vec2(-0.7, 0.7),
                                     vec2(-1.0, 0.0), vec2(-0.7, -0.7), vec2(0.0, -1.0), vec2(0.7, -0.7));
        for (int i = 0; i < 8; ++i) {
            vec2 around = clamp(vec2(position) + 0.06 * float(pass.height) * ring[i], vec2(0.0), vec2(pass.width, pass.height) - 1.0);
            lost += 0.125 * flowHidden(i & 1, around, flowAt(i & 1, around, 4), parameter(1), 4);
        }
    }
    float wrong = clamp((known * apart / seen - 0.08) * 6.0 + (1.0 - known) * max(1.0 - found, 2.0 * lost - 1.0), 0.0, 1.0);
    float back = parameter(2) * wrong;
    if (back > 0.0) {
        vec4 first = premultipliedTexel(thirdTexel(position));
        vec4 last = premultipliedTexel(secondTexel(position));
        vec4 plain = parameter(3) > 0.5 ? (time < 0.5 ? first : last) : first + (last - first) * time;
        result += (plain - result) * back;
    }
    return unpremultiplied(result);
}
