// Kernels of the Color page (CPU reference and layouts:
// Effects/Kernels/GradeKernels.h).
const int GradeCurvesHeader = 2;
const int GradeSegments = 256;
const float GradeGreyChroma = 0.04;
const vec3 GradeLuma = vec3(0.2126, 0.7152, 0.0722);
const float GradeTurn = 6.28318530717959;

vec3 gradePow(vec3 value, float power) { return sign(value) * pow(abs(value), vec3(power)); }

vec3 gradeEncode(vec3 value, int code) {
    if (code == 1) { // ACEScct
        return mix((log2(max(value, vec3(1e-10))) + 9.72) / 17.52, 10.5402377416545 * value + 0.0729055341958355,
                   lessThanEqual(value, vec3(0.0078125)));
    }
    return code == 2 ? gradePow(value, 1.0 / 2.4) : value;
}

vec3 gradeDecode(vec3 value, int code) {
    if (code == 1) {
        return mix(exp2(value * 17.52 - 9.72), (value - 0.0729055341958355) / 10.5402377416545,
                   lessThanEqual(value, vec3(0.155251141552511)));
    }
    return code == 2 ? gradePow(value, 2.4) : value;
}

struct GradeColor {
    vec2 plane; // across the grey axis
    float hue;
    float chroma;
    float luma;
};

GradeColor gradeColor(vec3 c, bool aces) {
    GradeColor result;
    result.luma = dot(c, GradeLuma);
    result.plane = vec2(c.r - 0.5 * (c.g + c.b), 0.866025404 * (c.g - c.b));
    result.hue = result.plane == vec2(0.0) ? 0.0 : fract(atan(result.plane.y, result.plane.x) / GradeTurn);
    result.chroma = clamp(length(result.plane) * (aces ? 2.0 : 1.0), 0.0, 1.0);
    return result;
}

float gradeHueWeight(float chroma) { return smoothstep(0.0, GradeGreyChroma, chroma); }

float gradeTone(int first, float x) {
    float at = x * float(GradeSegments);
    int left = clamp(int(floor(at)), 0, GradeSegments - 1);
    float value = parameter(first + left);
    return value + (parameter(first + left + 1) - value) * (at - float(left));
}

// First sample of curve `curve`; -1 = it is not there.
int gradeCurveAt(int bits, int curve) {
    return ((bits >> curve) & 1) == 0 ? -1
                                      : GradeCurvesHeader + bitCount(bits & ((1 << curve) - 1)) * (GradeSegments + 1);
}

float gradeCurveValue(int bits, int curve, float x) {
    int first = gradeCurveAt(bits, curve);
    return first < 0 ? 0.5 : gradeTone(first, clamp(x, 0.0, 1.0));
}

vec3 gradeCurves(vec3 rgb) {
    int code = int(parameter(0));
    int bits = int(parameter(1));
    vec3 c = gradeEncode(max(rgb, vec3(0.0)), code);
    for (int channel = 0; channel < 3; ++channel) {
        int first = gradeCurveAt(bits, 1 + channel);
        if (first >= 0) {
            c[channel] = gradeTone(first, c[channel]);
        }
    }
    int first = gradeCurveAt(bits, 0);
    if (first >= 0) {
        float luma = dot(c, GradeLuma);
        c += gradeTone(first, luma) - luma;
    }
    if (bits >= 16) {
        GradeColor color = gradeColor(c, code == 1);
        float weight = gradeHueWeight(color.chroma);
        float turn = (gradeCurveValue(bits, 4, color.hue) - 0.5) * GradeTurn * weight;
        float gain = (1.0 + (2.0 * gradeCurveValue(bits, 5, color.hue) - 1.0) * weight) *
                     2.0 * gradeCurveValue(bits, 7, color.luma) * 2.0 * gradeCurveValue(bits, 8, color.chroma);
        float luma = color.luma + (gradeCurveValue(bits, 6, color.hue) - 0.5) * 0.5 * weight;
        float cosine = cos(turn) * gain;
        float sine = sin(turn) * gain;
        float a = (color.plane.x * cosine - color.plane.y * sine) / 3.0;
        float b = (color.plane.x * sine + color.plane.y * cosine) * 0.577350269;
        vec3 plane = vec3(2.0 * a, b - a, -a - b);
        c = luma - dot(plane, GradeLuma) + plane;
    }
    return gradeDecode(c, code) + min(rgb, vec3(0.0));
}

float gradeRange(float x, float low, float high, float soft) {
    float rise = low <= 0.0 ? 1.0 : (soft > 0.0 ? smoothstep(low - soft, low, x) : (x >= low ? 1.0 : 0.0));
    float fall = high >= 1.0 ? 1.0 : (soft > 0.0 ? 1.0 - smoothstep(high, high + soft, x) : (x <= high ? 1.0 : 0.0));
    return rise * fall;
}

vec4 gradeQualify(ivec2 position) {
    int code = int(parameter(0));
    GradeColor color = gradeColor(gradeEncode(max(fetch(position).rgb, vec3(0.0)), code), code == 1);
    float mask = 1.0;
    if (parameter(10) > 0.5) {
        float distance = abs(fract(color.hue - parameter(1) + 0.5) - 0.5);
        float near = parameter(3) > 0.0 ? 1.0 - smoothstep(parameter(2), parameter(2) + parameter(3), distance)
                                        : (distance <= parameter(2) ? 1.0 : 0.0);
        mask *= near * gradeHueWeight(color.chroma);
    }
    if (parameter(11) > 0.5) {
        mask *= gradeRange(color.chroma, parameter(4), parameter(5), parameter(6));
    }
    if (parameter(12) > 0.5) {
        mask *= gradeRange(color.luma, parameter(7), parameter(8), parameter(9));
    }
    return vec4(parameter(13) > 0.5 ? 1.0 - mask : mask);
}

// Current = a parallel stage, second = its input, third = the sum so far.
vec4 gradeSum(ivec2 position) {
    vec4 sum = thirdTexel(position);
    return vec4(sum.rgb + (fetch(position).rgb - secondTexel(position).rgb), sum.a);
}

vec3 gradeLutEntry(ivec3 cell, int points, int columns) {
    return texelFetch(secondImage, ivec2((cell.b % columns) * points + cell.r, cell.b / columns * points + cell.g), 0).rgb;
}

vec3 gradeLut(vec3 rgb) {
    int points = int(parameter(1));
    int columns = int(parameter(2));
    int code = int(parameter(3));
    int size = points > 0 ? points : int(parameter(5));
    vec3 low = parameterVector(6);
    vec3 at = clamp((gradeEncode(rgb, code) - low) / (parameterVector(9) - low), 0.0, 1.0) * float(size - 1);
    ivec3 cell = min(ivec3(at), ivec3(size - 2));
    vec3 t = at - vec3(cell);
    vec3 result;
    if (points == 0) {
        for (int c = 0; c < 3; ++c) {
            result[c] = mix(texelFetch(secondImage, ivec2(cell[c], 0), 0)[c],
                            texelFetch(secondImage, ivec2(cell[c] + 1, 0), 0)[c], t[c]);
        }
    } else {
        // Tetrahedral: along the axes from the largest share to the smallest.
        ivec3 rank = ivec3(int(t.g > t.r) + int(t.b > t.r), int(t.r >= t.g) + int(t.b > t.g), int(t.r >= t.b) + int(t.g >= t.b));
        ivec3 first = ivec3(equal(rank, ivec3(0)));
        ivec3 both = ivec3(lessThanEqual(rank, ivec3(1)));
        vec3 shares = vec3(dot(t, vec3(first)), dot(t, vec3(equal(rank, ivec3(1)))), dot(t, vec3(equal(rank, ivec3(2)))));
        vec3 c0 = gradeLutEntry(cell, points, columns);
        vec3 c1 = gradeLutEntry(cell + first, points, columns);
        vec3 c2 = gradeLutEntry(cell + both, points, columns);
        vec3 c3 = gradeLutEntry(cell + ivec3(1), points, columns);
        result = c0 + (c1 - c0) * shares.x + (c2 - c1) * shares.y + (c3 - c2) * shares.z;
    }
    return mix(rgb, gradeDecode(result, code), parameter(4));
}
