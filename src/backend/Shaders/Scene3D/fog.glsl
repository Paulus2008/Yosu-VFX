// The fog of a scene (SceneFog): it lies on a ground and thins out above it, e-fold by
// e-fold or as a curve says, or it gets thicker with the level distance from the camera, or
// both. How much of it is on a way is known without a march; its light is looked for in
// chunks of the way that each hold as much of it. Included after scene.glsl, by the
// rasteriser and by paths.

const int FogKnots = 32;   // of each curve in camera.fogCurve: density and all of it below
const float FogEnd = 1e7;  // metres: where nothing is
const int FogUp = 1;       // bits of fogShape.w
const int FogOut = 2;
const int FogUpCurved = 4;
struct FogWay {
    vec3 eye;
    vec3 way;
    float passed; // metres from the camera to `eye`, along all it came by
    float level;  // of them those that were level
};
FogWay fogFrom(vec3 camera_, vec3 way) { return FogWay(camera_, way, 0.0, 0.0); }

bool fogThere() { return camera.fog.w > 0.0; }
bool fogIs(int bit) { return (int(camera.fogShape.w) & bit) != 0; }
vec2 fogKnot(int k) {
    vec4 pair = camera.fogCurve[k >> 1];
    return (k & 1) == 0 ? pair.xy : pair.zw;
}
float fogAtKnot(int first, float place) { // 0 to 1 of a curve
    place = clamp(place, 0.0, 1.0) * float(FogKnots - 1);
    int k = min(int(place), FogKnots - 2);
    return mix(fogKnot(first + k).x, fogKnot(first + k + 1).x, place - float(k));
}
float fogDensity(float y) { // of that on the ground, by the height alone
    float up = (y - camera.fogShape.x) / camera.fogShape.y;
    if (!fogIs(FogUp)) {
        return 1.0;
    }
    return !fogIs(FogUpCurved) ? exp(-max(up, 0.0)) : up >= 1.0 ? 0.0 : fogAtKnot(0, up);
}
float fogBelow(float y) { // metres of the density of the ground from there up to y
    float up = (y - camera.fogShape.x) / camera.fogShape.y;
    float high = camera.fogShape.y;
    if (!fogIs(FogUpCurved)) {
        return high * (up <= 0.0 ? up : 1.0 - exp(-up));
    }
    if (up <= 0.0) {
        return high * up * fogKnot(0).x;
    }
    float place = min(up, 1.0) * float(FogKnots - 1);
    int k = min(int(place), FogKnots - 2);
    float t = place - float(k);
    vec2 a = fogKnot(k);
    return high * (a.y + t * (a.x + 0.5 * t * (fogKnot(k + 1).x - a.x)) / float(FogKnots - 1));
}
float fogFirst(FogWay w) { return max(camera.fogLook.y - w.passed, 0.0); }
float fogBetween(FogWay w, float a, float b) { // the integral of its density over the height
    if (!fogIs(FogUp)) {
        return b - a;
    }
    float y = w.eye.y + w.way.y * a;
    float rise = w.way.y * (b - a);
    float mean = abs(rise) < 0.01 * camera.fogShape.y ? fogDensity(y + 0.5 * rise) : (fogBelow(y + rise) - fogBelow(y)) / rise;
    return max(mean, 0.0) * (b - a);
}
// Of a way of `far` metres: the integral of its density.
float fogOn(FogWay w, float far) {
    float a = min(fogFirst(w), far);
    if (!fogIs(FogOut)) {
        return camera.fog.w * fogBetween(w, a, far);
    }
    // Knot by knot of the curve, that is met at `level` metres a metre of the way.
    float level = max(length(w.way.xz), 1e-6);
    float each = camera.fogShape.z / float(FogKnots - 1);
    float sum = 0.0;
    for (int k = int(min((a * level + w.level) / each, float(FogKnots - 1))); k < FogKnots - 1 && a < far; ++k) {
        float b = min(max((float(k + 1) * each - w.level) / level, a), far);
        sum += fogAtKnot(FogKnots, (0.5 * (a + b) * level + w.level) / camera.fogShape.z) * fogBetween(w, a, b);
        a = b;
    }
    return camera.fog.w * (sum + (a < far ? fogKnot(2 * FogKnots - 1).x * fogBetween(w, a, far) : 0.0));
}
float fogHides(FogWay w, float far) { return camera.fogLook.z * (1.0 - exp(-fogOn(w, far))); }
// Where on it `share` of what is seen of the fog has been passed.
float fogPlace(FogWay w, float far, float share) {
    float wanted = -log(1.0 - share * (1.0 - exp(-fogOn(w, far))));
    float low = log(0.01);
    float high = log(max(far - fogFirst(w), 0.02));
    for (int i = 0; i < 18; ++i) {
        float middle = 0.5 * (low + high);
        if (fogOn(w, fogFirst(w) + exp(middle)) < wanted) {
            low = middle;
        } else {
            high = middle;
        }
    }
    return min(fogFirst(w) + exp(high), far);
}
// Henyey and Greenstein: how much of what comes from there goes on towards the eye, 1 / sr.
float fogPhase(float cosine) {
    float g = camera.fogLook.x;
    float d = 1.0 + g * g - 2.0 * g * cosine;
    return (1.0 - g * g) / (4.0 * Pi * d * sqrt(d));
}

#ifndef FX_PATHS
// Light of the surrounding that fog sends to the eye: narrower the more it scatters ahead.
vec3 fogSky(vec3 way) {
    vec3 light = camera.ambient.rgb;
    if (camera.counts.z != 0) {
        float finest = log2(float(textureSize(environmentPicture, 0).x));
        light += mix(environmentAt(way, max(finest - 1.0, 0.0)), environmentAt(way, max(finest - 3.0, 0.0)), clamp(camera.fogLook.x, 0.0, 1.0));
    } else if (camera.counts.x == 0 && camera.ambient.w > 0.5) {
        light += 1.0; // headlight
    }
    return light;
}
vec3 fogLit(vec3 at, vec3 way, bool shaded) {
    vec3 sum = vec3(0.0);
    for (int i = 0; i < camera.counts.x; ++i) {
        vec3 toLight;
        float away;
        vec3 light = arriving(lights[i], at, toLight, away) * Pi * fogPhase(dot(way, toLight));
        sum += max(light.r, max(light.g, light.b)) > 1e-6 && shaded ? light * openTo(i, at, toLight, toLight, away) : light;
    }
    return sum;
}
// Of all of the fog up to `far`, as if nothing took any of it: `chunks` of it, each lit on its own.
vec3 fogAlong(FogWay w, float far, int chunks, float turn) {
    vec3 sum = vec3(0.0);
    for (int i = 0; i < (camera.counts.x > 0 ? chunks : 0); ++i) {
        sum += fogLit(w.eye + w.way * fogPlace(w, far, (float(i) + turn) / float(chunks)), w.way, true) / float(chunks);
    }
    return camera.fog.rgb * (sum + fogSky(w.way));
}
#endif
