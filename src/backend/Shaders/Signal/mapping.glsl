// The codes of the output transform for the screen: Color/Signal/SignalMapping.cpp,
// line by line. `rows`: the primaries; their w: curve of the picture, curve of the
// screen, and whether anything is converted. `peaks`: of both, in 100 nits.
// Needs transfer.glsl.

float pqCode(float light) { return encodeSignal(vec3(light), TransferPq).x; }

float rolledOff(float light, float source, float target) {
    float top = pqCode(source);
    float limit = pqCode(target) / top;
    float knee = 1.5 * limit - 0.5;
    float value = min(pqCode(light) / top, 1.0);
    if (value <= knee) {
        return light;
    }
    float t = (value - knee) / (1.0 - knee);
    float t2 = t * t;
    float t3 = t2 * t;
    float rolled = (2.0 * t3 - 3.0 * t2 + 1.0) * knee + (t3 - 2.0 * t2 + t) * (1.0 - knee) + (3.0 * t2 - 2.0 * t3) * limit;
    return decodeSignal(vec3(rolled * top), TransferPq).x;
}

bool isHdrTransfer(int transfer) { return transfer == TransferPq || transfer == TransferHlg; }

vec3 mapSignal(vec3 code, vec4 rows[3], vec2 peaks) {
    if (rows[2].w < 0.5) {
        return code;
    }
    vec3 coded = decodeSignal(code, int(rows[0].w));
    vec3 light = vec3(dot(rows[0].xyz, coded), dot(rows[1].xyz, coded), dot(rows[2].xyz, coded));
    int target = int(rows[1].w);
    float least = min(light.r, min(light.g, light.b));
    if (least < 0.0) {
        vec3 weights = isHdrTransfer(target) ? vec3(0.2627, 0.6780, 0.0593) : vec3(0.2126, 0.7152, 0.0722);
        float grey = max(dot(weights, light), 0.0);
        light = max(grey + (light - grey) * (grey / max(grey - least, 1e-9)), 0.0);
    }
    float most = max(light.r, max(light.g, light.b));
    if (peaks.y < peaks.x && most > 0.0) {
        light *= rolledOff(most, peaks.x, peaks.y) / most;
    }
    return encodeSignal(light, target);
}

// A colour of the interface (sRGB): on an HDR screen its white has 203 nits.
vec3 interfaceSignal(vec3 srgb, int target) {
    if (!isHdrTransfer(target)) {
        return srgb;
    }
    const mat3 wide = mat3(0.6274039, 0.0690973, 0.0163914, 0.3292830, 0.9195404, 0.0880133, 0.0433131, 0.0113623, 0.8955953);
    return encodeSignal(wide * decodeSignal(srgb, TransferSrgb) * 2.03, target);
}
