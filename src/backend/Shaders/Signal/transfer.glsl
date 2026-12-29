// Code values <-> light (1.0 = 100 nits). The numbers are those of
// Color/Signal/VideoSignal.cpp; `transfer` is a SignalTransfer.

const int TransferGamma24 = 0;
const int TransferGamma26 = 1;
const int TransferSrgb = 2;
const int TransferPq = 3;
const int TransferHlg = 4;
const int TransferLinear = 5;
const int TransferAcesCct = 6;

vec3 signedPower(vec3 value, float exponent) {
    return sign(value) * pow(abs(value), vec3(exponent));
}

vec3 decodeSignal(vec3 code, int transfer) {
    if (transfer == TransferGamma24) {
        return signedPower(code, 2.4);
    }
    if (transfer == TransferGamma26) {
        return signedPower(code, 2.6);
    }
    if (transfer == TransferSrgb) {
        vec3 v = abs(code);
        return sign(code) * mix(pow((v + 0.055) / 1.055, vec3(2.4)), v / 12.92, lessThanEqual(v, vec3(0.04045)));
    }
    if (transfer == TransferPq) {
        vec3 p = pow(clamp(code, 0.0, 1.0), vec3(1.0 / 78.84375));
        return 100.0 * pow(max(p - 0.8359375, 0.0) / (18.8515625 - 18.6875 * p), vec3(1.0 / 0.1593017578125));
    }
    if (transfer == TransferHlg) {
        vec3 v = max(code, 0.0);
        vec3 scene = mix((exp((v - 0.55991073) / 0.17883277) + 0.28466892) / 12.0, v * v / 3.0, lessThanEqual(v, vec3(0.5)));
        return 10.0 * pow(scene, vec3(1.2));
    }
    if (transfer == TransferAcesCct) {
        const float slope = 10.5402377416545;
        const float offset = 0.0729055341958355;
        return mix(exp2(min(code, 1.5) * 17.52 - 9.72), (code - offset) / slope, lessThanEqual(code, vec3(slope * 0.0078125 + offset)));
    }
    return code;
}

vec3 encodeSignal(vec3 light, int transfer) {
    if (transfer == TransferGamma24) {
        return signedPower(light, 1.0 / 2.4);
    }
    if (transfer == TransferGamma26) {
        return signedPower(light, 1.0 / 2.6);
    }
    if (transfer == TransferSrgb) {
        vec3 v = abs(light);
        return sign(light) * mix(1.055 * pow(v, vec3(1.0 / 2.4)) - 0.055, v * 12.92, lessThanEqual(v, vec3(0.0031308)));
    }
    if (transfer == TransferPq) {
        vec3 p = pow(max(light, 0.0) / 100.0, vec3(0.1593017578125));
        return pow((0.8359375 + 18.8515625 * p) / (1.0 + 18.6875 * p), vec3(78.84375));
    }
    if (transfer == TransferHlg) {
        vec3 scene = pow(max(light, 0.0) / 10.0, vec3(1.0 / 1.2));
        return mix(0.17883277 * log(max(12.0 * scene - 0.28466892, 1e-6)) + 0.55991073, sqrt(3.0 * scene), lessThanEqual(scene, vec3(1.0 / 12.0)));
    }
    if (transfer == TransferAcesCct) {
        return mix((log2(max(light, 1e-9)) + 9.72) / 17.52, 10.5402377416545 * light + 0.0729055341958355, lessThanEqual(light, vec3(0.0078125)));
    }
    return light;
}
