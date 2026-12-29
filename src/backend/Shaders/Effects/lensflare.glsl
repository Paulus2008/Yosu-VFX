// Lens flares (FlareProgram; CPU reference and comments: Effects/Kernels/LensFlare.cpp).

const int FlareColumns = 32;
const int FlareRows = 18;
const int FlareDetected = 0;
const int FlareFormat = 1;
const int FlareOnly = 5;
const int FlareBlades = 6;
const int FlareTurn = 7;
const int FlareRoundness = 8;
const int FlareSqueeze = 9;
const int FlareGlow = 10;
const int FlareGlowSize = 11;
const int FlareStreak = 12;
const int FlareStreakLength = 13;
const int FlareStreakThickness = 14;
const int FlareStreakTint = 15;
const int FlareStreakTurn = 18;
const int FlareStar = 19;
const int FlareStarSize = 20;
const int FlareHalo = 21;
const int FlareHaloSize = 22;
const int FlareDispersion = 23;
const int FlareDirt = 24;
const int FlareDirtScale = 25;
const int FlareDirtPicture = 26;
const int FlareGivenCount = 27;
const int FlareGhostCount = 28;
const int FlareHeader = 29;
const int FlareLightFloats = 5;
const int FlareGhostFloats = 7;
const float FlarePi = 3.14159265;

// Kernel 88.
vec4 flareTiles(ivec2 position) {
    ivec2 size = ivec2(parameter(2), parameter(3));
    ivec2 tile = ivec2(position.x % FlareColumns, position.y);
    ivec2 cells = ivec2(FlareColumns, FlareRows);
    ivec2 first = tile * size / cells;
    ivec2 last = (tile + 1) * size / cells;
    float threshold = max(parameter(0), 0.0);
    float knee = max(threshold * clamp(parameter(1), 0.0, 1.0), 1e-5);
    vec3 sum = vec3(0.0);
    for (int y = first.y; y < last.y; ++y) {
        for (int x = first.x; x < last.x; ++x) {
            vec4 texel = sourceTexel(ivec2(x, y));
            vec3 rgb = max(texel.rgb, vec3(0.0));
            float brightness = max(rgb.r, max(rgb.g, rgb.b));
            float soft = clamp(brightness - threshold + knee, 0.0, 2.0 * knee);
            soft = soft * soft / (4.0 * knee);
            float share = max(soft, brightness - threshold) / max(brightness, 1e-5) * texel.a;
            if (position.x < FlareColumns) {
                float weight = share * dot(rgb, vec3(0.2126, 0.7152, 0.0722));
                sum += weight * vec3((vec2(x, y) + 0.5) / vec2(size), 1.0);
            } else {
                sum += share * rgb;
            }
        }
    }
    return vec4(sum / (float(size.x) * float(size.y)), 1.0);
}

// Kernel 89.
vec4 flareGather(ivec2 position) {
    ivec2 tile = ivec2(position.x % FlareColumns, position.y);
    int upper = position.x - tile.x;
    float own = sourceTexel(tile).z;
    if (!(own > 0.0)) {
        return vec4(0.0, 0.0, 0.0, 1.0);
    }
    vec3 sum = vec3(0.0);
    for (int j = -1; j <= 1; ++j) {
        for (int i = -1; i <= 1; ++i) {
            ivec2 there = tile + ivec2(i, j);
            if (any(lessThan(there, ivec2(0))) || there.x >= FlareColumns || there.y >= FlareRows) {
                continue;
            }
            float other = sourceTexel(there).z;
            bool before = j < 0 || (j == 0 && i < 0);
            if (other > own || (before && other == own)) {
                return vec4(0.0, 0.0, 0.0, 1.0);
            }
            sum += sourceTexel(there + ivec2(upper, 0)).rgb;
        }
    }
    return vec4(sum, 1.0);
}

// Kernel 90.
vec4 flareLights(ivec2 position) {
    int wanted = position.x / 2;
    int count = int(parameter(0));
    if (wanted >= count) {
        return vec4(0.0, 0.0, 0.0, 1.0);
    }
    float last = 1e30;
    int lastAt = -1;
    int found = -1;
    float weight = 0.0;
    float left = 0.0;
    for (int rank = 0; rank <= count; ++rank) {
        float best = 0.0;
        int bestAt = -1;
        for (int at = 0; at < FlareColumns * FlareRows; ++at) {
            float w = sourceTexel(ivec2(at % FlareColumns, at / FlareColumns)).z;
            if (w > best && (w < last || (w == last && at > lastAt))) {
                best = w;
                bestAt = at;
            }
        }
        if (rank == wanted) {
            found = bestAt;
            weight = best;
        }
        if (bestAt < 0) {
            break;
        }
        left = rank == count ? best : 0.0;
        last = best;
        lastAt = bestAt;
    }
    if (found < 0) {
        return vec4(0.0, 0.0, 0.0, 1.0);
    }
    float share = 1.0 - left / weight;
    ivec2 tile = ivec2(found % FlareColumns, found / FlareColumns);
    if (position.x % 2 == 0) {
        return vec4(sourceTexel(tile).xy / weight, weight * share, 1.0);
    }
    vec3 colour = sourceTexel(tile + ivec2(FlareColumns, 0)).rgb;
    float scale = 250.0 * share / (1.0 + 250.0 / 6.0 * max(colour.r, max(colour.g, colour.b)));
    return vec4(colour * scale, 1.0);
}

float flareRandom(uvec2 cell, uint salt) {
    uint h = cell.x * 73856093u ^ cell.y * 19349663u ^ salt * 83492791u;
    h = h * 747796405u + 2891336453u;
    h = ((h >> ((h >> 28u) + 4u)) ^ h) * 277803737u;
    h = (h >> 22u) ^ h;
    return float(h >> 8u) * (1.0 / 16777216.0);
}

float irisRadius(vec2 v) {
    float d = length(v);
    float sector = 2.0 * FlarePi / parameter(FlareBlades);
    float turn = (atan(v.y, v.x + 1e-9) + parameter(FlareTurn)) / sector;
    turn -= floor(turn + 0.5);
    return mix(d * cos(turn * sector) / cos(0.5 * sector), d, parameter(FlareRoundness));
}

float flareDust(vec2 at, float scale) {
    float sum = 0.0;
    for (int layer = 0; layer < 2; ++layer) {
        vec2 g = at * ((layer == 0 ? 7.0 : 19.0) / scale) + 512.0;
        vec2 cell = floor(g);
        for (int j = -1; j <= 1; ++j) {
            for (int i = -1; i <= 1; ++i) {
                vec2 there = cell + vec2(i, j);
                uvec2 id = uvec2(ivec2(there));
                uint salt = uint(layer * 4);
                vec2 v = g - there - vec2(flareRandom(id, salt), flareRandom(id, salt + 1u));
                float r = length(v) / mix(0.08, 0.42, flareRandom(id, salt + 2u));
                sum += (1.0 - smoothstep(0.7, 1.0, r)) * (0.4 + 0.6 * smoothstep(0.3, 1.0, r)) * flareRandom(id, salt + 3u) *
                       (layer == 0 ? 0.6 : 0.4);
            }
        }
    }
    return sum;
}

vec3 flareOf(vec2 q, vec2 light) {
    const vec3 shift = vec3(1.0, 0.0, -1.0);
    vec2 v = q - light;
    float d = length(v);
    vec3 value = vec3(0.0);
    if (parameter(FlareGlow) > 0.0) {
        float r = d / parameter(FlareGlowSize);
        float g = 1.0 / (1.0 + 12.0 * r * r);
        value += parameter(FlareGlow) * g * g;
    }
    if (parameter(FlareStreak) > 0.0) {
        float c = cos(parameter(FlareStreakTurn));
        float s = sin(parameter(FlareStreakTurn));
        float left = max(1.0 - abs(v.x * c + v.y * s) / parameter(FlareStreakLength), 0.0);
        float b = (v.y * c - v.x * s) / parameter(FlareStreakThickness);
        float squared = left * left;
        value += parameter(FlareStreak) * squared * (exp(-b * b) + 0.18 * exp(-0.04 * b * b)) *
                 mix(parameterVector(FlareStreakTint), vec3(1.0), squared * squared * squared);
    }
    if (parameter(FlareStar) > 0.0) {
        float blades = parameter(FlareBlades);
        float sector = 2.0 * FlarePi / (mod(blades, 2.0) > 0.5 ? 2.0 * blades : blades);
        float angle = atan(v.y, v.x + 1e-9) + parameter(FlareTurn);
        float turn = angle / sector;
        turn -= floor(turn + 0.5);
        float across = d * sin(turn * sector) / (0.0012 + 0.012 * d);
        across = exp(-across * across) * d / (d + 0.004);
        float reach = parameter(FlareStarSize) * (0.75 + 0.25 * cos(3.0 * angle + 1.3));
        vec3 left = max(1.0 - d / (reach * (1.0 + 0.15 * shift)), vec3(0.0));
        value += parameter(FlareStar) * across * left * left;
    }
    if (parameter(FlareHalo) > 0.0) {
        float size = parameter(FlareHaloSize);
        vec3 ring = (d - size * (1.0 + parameter(FlareDispersion) * shift)) / (0.035 * size);
        value += 0.12 * parameter(FlareHalo) * exp(-ring * ring);
    }
    int first = FlareHeader + int(parameter(FlareGivenCount)) * FlareLightFloats;
    int ghosts = int(parameter(FlareGhostCount));
    for (int index = 0; index < ghosts; ++index) {
        int g = first + index * FlareGhostFloats;
        vec3 part = parameter(FlareDispersion) * parameter(g + 3) * shift;
        for (int c = 0; c < 3; ++c) {
            float size = parameter(g + 1) * (1.0 + part[c]);
            vec2 at = (q + light * parameter(g) * (1.0 + part[c])) * vec2(parameter(FlareSqueeze), 1.0) / size;
            if (dot(at, at) > 2.6) {
                continue;
            }
            float r = irisRadius(at);
            float rim = smoothstep(0.7, 0.97, r);
            float rings = 0.5 + 0.5 * cos(38.0 * r);
            value[c] += parameter(g + 4 + c) * (1.0 - smoothstep(0.93, 1.0, r)) *
                        (0.45 + parameter(g + 2) * rim * rim * (0.75 + 0.25 * rings));
        }
    }
    return value;
}

// Kernel 91.
vec4 flareDraw(ivec2 position) {
    vec4 original = thirdTexel(position);
    vec2 size = vec2(pass.width, pass.height);
    vec2 start = vec2(parameter(FlareFormat), parameter(FlareFormat + 1));
    vec2 extent = vec2(parameter(FlareFormat + 2), parameter(FlareFormat + 3));
    vec2 aspect = vec2(size.x * extent.x / (size.y * extent.y), 1.0);
    vec2 q = (((vec2(position) + 0.5) / size - start) / extent - 0.5) * aspect;
    vec3 sum = vec3(0.0);
    vec3 lit = vec3(0.0);
    int detected = int(parameter(FlareDetected));
    int given = int(parameter(FlareGivenCount));
    for (int index = 0; index < detected + given; ++index) {
        vec2 at;
        vec3 colour;
        if (index < detected) {
            at = ((sourceTexel(ivec2(2 * index, 0)).xy - start) / extent - 0.5) * aspect;
            colour = sourceTexel(ivec2(2 * index + 1, 0)).rgb;
        } else {
            int light = FlareHeader + (index - detected) * FlareLightFloats;
            at = (vec2(parameter(light), parameter(light + 1)) - 0.5) * aspect;
            colour = parameterVector(light + 2);
        }
        if (!(max(colour.r, max(colour.g, colour.b)) > 0.0)) {
            continue;
        }
        sum += colour * flareOf(q, at);
        lit += colour * exp(-3.5 * length(q - at));
    }
    if (parameter(FlareDirt) > 0.0) {
        vec4 glass = parameter(FlareDirtPicture) > 0.5 ? secondTexel(position)
                                                       : vec4(vec3(flareDust(q, parameter(FlareDirtScale))), 1.0);
        sum += parameter(FlareDirt) * lit * max(glass.rgb, vec3(0.0)) * glass.a;
    }
    float base = parameter(FlareOnly) > 0.5 ? 0.0 : original.a;
    float coverage = clamp(max(sum.r, max(sum.g, sum.b)), 0.0, 1.0);
    float alpha = base + (1.0 - base) * coverage;
    return vec4(alpha > 0.0 ? (original.rgb * base + sum) / alpha : vec3(0.0), alpha);
}
