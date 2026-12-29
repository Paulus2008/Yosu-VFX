// Transition of two layers (kernel Mix, parameters: Composition/
// TransitionProgram.h). Premultiplied math, straight alpha out; areas without a
// layer are transparent. CPU: TransitionProgram.cpp, function by function.
const int TransitionCrossDissolve = 0;
const int TransitionWipe = 3;
const int TransitionSlide = 4;
const int TransitionPush = 5;
const int TransitionIris = 7;
const int TransitionClock = 8;
const int TransitionZoom = 9;
const int TransitionWhipPan = 10;
const int TransitionLensBlur = 12;
const int TransitionLightLeak = 13;
const int TransitionFilmBurn = 14;
const int TransitionGlitch = 15;
const int TransitionSplit = 16;
const int TransitionCameraPush = 17;

const int MixWeight = 0;
const int MixKind = 1;
const int MixProgress = 2;
const int MixIncoming = 3;
const int MixDirection = 4;
const int MixSoftness = 6;
const int MixBorder = 7;
const int MixColour = 8;
const int MixBlur = 11;
const int MixAmount = 12;
const int MixSwell = 13;
const int MixDepth = 14;

const int MotionSamples = 32;
const int CameraSamples = 48;
const int LensSamples = 96;

float eased(float t) { return t * t * (3.0 - 2.0 * t); }
float easeSpeed(float t) { return 6.0 * t * (1.0 - t); }
float smoothly(float low, float high, float value) { return eased(clamp((value - low) / (high - low), 0.0, 1.0)); }
ivec2 wholePixels(vec2 value) { return ivec2(floor(value + 0.5)); }

float noiseAt(ivec2 at, uint seed) {
    uint h = uint(at.x) * 374761393u + uint(at.y) * 668265263u + seed * 2246822519u;
    h = (h ^ (h >> 13)) * 1274126177u;
    h ^= h >> 16;
    return float(h & 0xFFFFFFu) / 16777216.0;
}

float cloud(vec2 at) {
    float sum = 0.0;
    float weight = 0.5;
    for (uint octave = 0u; octave < 3u; ++octave) {
        vec2 base = floor(at);
        ivec2 cell = ivec2(base);
        float u = eased(at.x - base.x);
        float v = eased(at.y - base.y);
        float top = noiseAt(cell, octave) * (1.0 - u) + noiseAt(cell + ivec2(1, 0), octave) * u;
        float low = noiseAt(cell + ivec2(0, 1), octave) * (1.0 - u) + noiseAt(cell + ivec2(1, 1), octave) * u;
        sum += weight * (top * (1.0 - v) + low * v);
        weight *= 0.5;
        at *= 2.0;
    }
    return sum / 0.875;
}

// Premultiplied texel of the incoming or outgoing layer.
vec4 transitionLayer(bool incoming, ivec2 position) {
    if (any(lessThan(position, ivec2(0))) || position.x >= pass.width || position.y >= pass.height) {
        return vec4(0.0);
    }
    return premultipliedTexel(incoming == (parameter(MixIncoming) > 0.5) ? secondTexel(position) : sourceTexel(position));
}

int mirroredIndex(int value, int size) {
    int period = 2 * size;
    int inside = value - period * int(floor(float(value) / float(period)));
    return inside < size ? inside : period - 1 - inside;
}

vec4 mirroredLayer(bool incoming, ivec2 position) {
    return transitionLayer(incoming, ivec2(mirroredIndex(position.x, pass.width), mirroredIndex(position.y, pass.height)));
}

vec4 sampledLayer(bool incoming, vec2 at) {
    vec2 base = floor(at);
    ivec2 cell = ivec2(base);
    vec2 part = at - base;
    return mix(mix(mirroredLayer(incoming, cell), mirroredLayer(incoming, cell + ivec2(1, 0)), part.x),
               mix(mirroredLayer(incoming, cell + ivec2(0, 1)), mirroredLayer(incoming, cell + ivec2(1, 1)), part.x), part.y);
}

vec4 dip(ivec2 position, float t) {
    vec4 colour = vec4(parameterVector(MixColour), 1.0);
    return t < 0.5 ? mix(transitionLayer(false, position), colour, t * 2.0) : mix(colour, transitionLayer(true, position), t * 2.0 - 1.0);
}

// 1 behind the wipe's edge, 0 ahead of it.
float behindEdge(float at, float edge, float softness) {
    return softness > 0.0 ? clamp((edge - at) / softness + 0.5, 0.0, 1.0) : (at < edge ? 1.0 : 0.0);
}

vec4 wipe(int kind, ivec2 position, float t, vec2 direction) {
    float softness = max(parameter(MixSoftness), 0.0);
    float border = max(parameter(MixBorder), 0.0);
    vec2 size = vec2(pass.width, pass.height);
    vec2 pixel = vec2(position) + 0.5;
    vec2 centred = pixel - 0.5 * size;
    float at;
    float span;
    if (kind == TransitionIris) {
        at = sqrt(dot(centred, centred));
        span = 0.5 * sqrt(dot(size, size));
    } else if (kind == TransitionClock) {
        float turn = atan(direction.x * centred.y - direction.y * centred.x, dot(direction, centred)) / (2.0 * 3.14159265);
        span = 3.14159265 * size.y;
        at = (turn < 0.0 ? turn + 1.0 : turn) * span;
    } else {
        vec2 extent = size * direction;
        at = dot(pixel, direction) - min(extent.x, 0.0) - min(extent.y, 0.0);
        span = abs(extent.x) + abs(extent.y);
    }
    float edge = softness + border > 0.0 ? t * (span + softness + border) - 0.5 * (softness + border) : floor(t * span + 0.5);
    float incoming = behindEdge(at, edge - 0.5 * border, softness);
    float line = behindEdge(at, edge + 0.5 * border, softness) - incoming;
    return transitionLayer(true, position) * incoming + vec4(parameterVector(MixColour), 1.0) * line +
           transitionLayer(false, position) * (1.0 - incoming - line);
}

float openedTo(float at, float edge, float softness) {
    return softness > 0.0 ? clamp((edge - at) / softness, 0.0, 1.0) : (at < edge ? 1.0 : 0.0);
}

// Cut through the middle: the halves move apart, a line at their edges.
vec4 splitApart(ivec2 position, float t, vec2 direction) {
    float softness = max(parameter(MixSoftness), 0.0);
    float border = max(parameter(MixBorder), 0.0);
    vec2 size = vec2(pass.width, pass.height);
    vec2 centred = vec2(position) + 0.5 - 0.5 * size;
    precise float at = centred.x * direction.x + centred.y * direction.y;
    float side = at < 0.0 ? -1.0 : 1.0;
    precise float moved = eased(t) * (0.5 * (abs(size.x * direction.x) + abs(size.y * direction.y)) + border + softness);
    float incoming = openedTo(abs(at), moved - border, softness);
    float line = openedTo(abs(at), moved, softness) - incoming;
    return transitionLayer(true, position) * incoming + vec4(parameterVector(MixColour), 1.0) * line +
           sampledLayer(false, vec2(position) - side * direction * moved) * (1.0 - incoming - line);
}

// Slide and Push in whole pixels, averaged over the open shutter.
vec4 movingLayers(ivec2 position, float t, vec2 direction, bool push) {
    float travel = min(direction.x != 0.0 ? float(pass.width) / abs(direction.x) : 1e9,
                       direction.y != 0.0 ? float(pass.height) / abs(direction.y) : 1e9);
    float smear = max(parameter(MixBlur), 0.0) * travel;
    int samples = clamp(int(ceil(smear)), 1, MotionSamples);
    vec4 total = vec4(0.0);
    for (int i = 0; i < samples; ++i) {
        float moved = floor(t * travel + 0.5 + ((float(i) + 0.5) / float(samples) - 0.5) * smear);
        vec4 over = transitionLayer(true, position + wholePixels(direction * (travel - moved)));
        vec4 under = transitionLayer(false, push ? position - wholePixels(direction * moved) : position);
        total += over + under * (1.0 - over.a);
    }
    return total / float(samples);
}

vec4 zoomedLayer(bool incoming, vec2 centred, float at) {
    precise vec2 seen = centred * exp(incoming ? parameter(MixDepth) - at : -at) + 0.5 * vec2(pass.width, pass.height) - 0.5;
    return sampledLayer(incoming, seen);
}

vec4 zoomed(ivec2 position, float t) {
    float depth = parameter(MixDepth);
    float share = smoothly(0.3, 0.7, t);
    float smear = depth * easeSpeed(t) * max(parameter(MixBlur), 0.0);
    int samples = smear > 0.0 ? CameraSamples : 1;
    vec2 centred = vec2(position) + 0.5 - 0.5 * vec2(pass.width, pass.height);
    vec4 total = vec4(0.0);
    for (int i = 0; i < samples; ++i) {
        float at = eased(t) * depth + ((float(i) + 0.5) / float(samples) - 0.5) * smear;
        if (share < 1.0) {
            total += zoomedLayer(false, centred, at) * (1.0 - share);
        }
        if (share > 0.0) {
            total += zoomedLayer(true, centred, at) * share;
        }
    }
    return total / float(samples);
}

vec4 whipPan(ivec2 position, float t, vec2 direction) {
    float travel = (abs(direction.x) * float(pass.width) + abs(direction.y) * float(pass.height)) * (1.0 + 2.0 * parameter(MixAmount));
    float share = smoothly(0.4, 0.6, t);
    float smear = travel * easeSpeed(t) * max(parameter(MixBlur), 0.0);
    int samples = smear > 1.0 ? CameraSamples : 1;
    vec4 total = vec4(0.0);
    for (int i = 0; i < samples; ++i) {
        precise float moved = eased(t) * travel + ((float(i) + 0.5) / float(samples) - 0.5) * smear;
        if (share < 1.0) {
            total += sampledLayer(false, vec2(position) - direction * moved) * (1.0 - share);
        }
        if (share > 0.0) {
            total += sampledLayer(true, vec2(position) + direction * (travel - moved)) * share;
        }
    }
    return total / float(samples);
}

vec4 cameraPush(ivec2 position, float t, vec2 direction) {
    vec2 size = vec2(pass.width, pass.height);
    float gap = 1.5 + parameter(MixAmount);
    float lean = 0.7 * parameter(MixAmount) * parameter(MixSwell);
    float smear = gap * easeSpeed(t) * max(parameter(MixBlur), 0.0);
    int samples = smear > 0.0 ? CameraSamples : 1;
    precise vec2 centred = (vec2(position) + 0.5 - 0.5 * size) / size.y;
    precise float along = centred.x * direction.x + centred.y * direction.y;
    precise float across = centred.y * direction.x - centred.x * direction.y;
    precise float away = 1.0 / max(1.0 - along * lean, 0.1);
    precise float u = (along + lean) * away - lean;
    precise float v = across * sqrt(1.0 + lean * lean) * away;
    precise vec2 plane = vec2(u * direction.x - v * direction.y, u * direction.y + v * direction.x);
    vec4 total = vec4(0.0);
    for (int i = 0; i < samples; ++i) {
        precise float gone = eased(t) * gap + ((float(i) + 0.5) / float(samples) - 0.5) * smear;
        float share = 1.0 - smoothly(0.12, 0.45, 1.0 - gone);
        if (share < 1.0) {
            precise vec2 near = plane * ((1.0 - gone) * size.y) + 0.5 * size - 0.5;
            total += sampledLayer(false, near) * (1.0 - share);
        }
        if (share > 0.0) {
            precise vec2 far = plane * ((1.0 + gap - gone) * size.y) + 0.5 * size - 0.5;
            total += sampledLayer(true, far) * share;
        }
    }
    return total / float(samples);
}

vec4 lensBlur(ivec2 position, float t) {
    float radius = parameter(MixAmount) * 0.08 * float(pass.height) * parameter(MixSwell);
    float share = smoothly(0.25, 0.75, t);
    int samples = radius > 0.5 ? LensSamples : 1;
    vec4 total = vec4(0.0);
    precise vec2 spoke = vec2(1.0, 0.0); // turns by the golden angle
    for (int i = 0; i < samples; ++i) {
        float r = samples > 1 ? radius * sqrt((float(i) + 0.5) / float(samples)) : 0.0;
        ivec2 at = position + wholePixels(r * spoke);
        if (share < 1.0) {
            total += mirroredLayer(false, at) * (1.0 - share);
        }
        if (share > 0.0) {
            total += mirroredLayer(true, at) * share;
        }
        spoke = vec2(spoke.x * -0.73736888 - spoke.y * 0.67549029, spoke.x * 0.67549029 + spoke.y * -0.73736888);
    }
    return total / float(samples);
}

vec4 lightLeak(ivec2 position, float t, vec2 direction) {
    vec2 size = vec2(pass.width, pass.height);
    vec2 at = (vec2(position) + 0.5 - 0.5 * size) / size.y;
    float along = dot(at, direction);
    float across = at.y * direction.x - at.x * direction.y;
    float reach = 0.5 * (abs(direction.x) * size.x + abs(direction.y) * size.y) / size.y;
    float light = 0.0;
    for (int i = 0; i < 3; ++i) {
        float n = float(i);
        float a = (along - (2.0 * t - 1.0) * (reach + 0.2) * (0.7 + 0.3 * n)) / (0.35 + 0.15 * n);
        float c = (across - 0.3 * (n - 1.0) - 0.15 * sin(4.0 * t + 2.0 * n)) / (0.45 + 0.1 * n);
        light += exp(-a * a - c * c);
    }
    light *= 3.0 * parameter(MixAmount) * parameter(MixSwell);
    vec4 sum = mix(transitionLayer(false, position), transitionLayer(true, position), smoothly(0.25, 0.75, t));
    sum.rgb += light * parameterVector(MixColour) * sum.a;
    return sum;
}

vec4 filmBurn(ivec2 position, float t) {
    vec2 at = (vec2(position) + 0.5) / float(pass.height);
    const float Edge = 0.12;
    float front = t * (1.0 + 2.0 * Edge) - Edge - cloud(3.0 * at); // > 0: burnt
    float hole = clamp(front / 0.01 + 0.5, 0.0, 1.0);
    float charred = clamp(1.0 + front / Edge, 0.0, 1.0);
    float glow = charred * charred * charred * (1.0 - hole);
    vec4 film = transitionLayer(false, position);
    film.rgb = film.rgb * (1.0 - charred) + 4.0 * parameter(MixAmount) * glow * parameterVector(MixColour) * film.a;
    return mix(film, transitionLayer(true, position), hole);
}

vec4 glitch(ivec2 position, float t) {
    float strength = parameter(MixSwell);
    int moment = int(floor(t * 16.0));
    int fine = int(floor((float(position.y) + 0.5) / float(pass.height) * 48.0));
    int row = noiseAt(ivec2(fine / 6, moment), 1u) < 0.5 ? fine / 6 : 100 + fine;
    bool torn = noiseAt(ivec2(row, moment), 2u) < 0.75 * strength;
    float reach = parameter(MixAmount) * 0.25 * float(pass.height);
    float shift = torn ? (2.0 * noiseAt(ivec2(row, moment), 3u) - 1.0) * reach * strength : 0.0;
    float apart = 0.08 * reach * strength * (torn ? 2.0 : 1.0);
    bool incoming = noiseAt(ivec2(row, moment), 4u) < smoothly(0.2, 0.8, t);
    vec4 middle = mirroredLayer(incoming, position + ivec2(floor(shift + 0.5), 0));
    float red = mirroredLayer(incoming, position + ivec2(floor(shift + apart + 0.5), 0)).r;
    float blue = mirroredLayer(incoming, position + ivec2(floor(shift - apart + 0.5), 0)).b;
    return vec4(red, middle.g, blue, middle.a);
}

vec4 mixLayers(ivec2 position) {
    int kind = int(parameter(MixKind) + 0.5);
    float t = parameter(MixProgress);
    vec2 direction = vec2(parameter(MixDirection), parameter(MixDirection + 1));
    vec4 sum;
    if (kind == TransitionCrossDissolve) {
        sum = premultipliedTexel(fetch(position)) * (1.0 - parameter(MixWeight)) + premultipliedTexel(secondTexel(position)) * parameter(MixWeight);
    } else if (kind == TransitionWipe || kind == TransitionIris || kind == TransitionClock) {
        sum = wipe(kind, position, t, direction);
    } else if (kind == TransitionSlide || kind == TransitionPush) {
        sum = movingLayers(position, t, direction, kind == TransitionPush);
    } else if (kind == TransitionZoom) {
        sum = zoomed(position, t);
    } else if (kind == TransitionWhipPan) {
        sum = whipPan(position, t, direction);
    } else if (kind == TransitionCameraPush) {
        sum = cameraPush(position, t, direction);
    } else if (kind == TransitionLensBlur) {
        sum = lensBlur(position, t);
    } else if (kind == TransitionLightLeak) {
        sum = lightLeak(position, t, direction);
    } else if (kind == TransitionFilmBurn) {
        sum = filmBurn(position, t);
    } else if (kind == TransitionSplit) {
        sum = splitApart(position, t, direction);
    } else if (kind == TransitionGlitch) {
        sum = glitch(position, t);
    } else {
        sum = dip(position, t);
    }
    return unpremultiplied(sum);
}
