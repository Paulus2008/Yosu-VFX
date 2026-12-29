// Everything that shines, as something to aim at: the lights of the scene (points and
// spots are balls as wide as they are soft, parallel light comes out of a cone, an area
// is a rectangle), surfaces that send light, the environment. One of them is chosen by
// what it would give the point; what a ray finds by itself is weighed against that.

const int SkyCells = 512; // across and down, of the finest level of the tree
const int SkyLevels = 9;

struct Aim {
    vec3 way;
    float far;
    vec3 light; // that arrives, over the chance of having asked for it
    float pdf;  // per steradian; 0: no ray meets it by itself
    bool casts;
    int small;    // the light, if water makes caustics of it (caustics.glsl); else -1
    float chance; // of having chosen it
};
const float Certain = 1e30; // Start::pdf behind water: nothing but the ray itself finds large lights
// Where a ray started that may meet a light by itself.
struct Start {
    vec3 at;
    vec3 normal;
    float total; // of what all lights would give there
    float pdf;   // of the ray; 0: nothing was aimed at there
};

// `n` 0: in the midst of smoke, where light from everywhere counts.
float upTo(vec3 n, vec3 toMiddle, float away, float radius) {
    return n == vec3(0.0) || away <= radius ? 1.0 : clamp(dot(n, toMiddle) + radius / away, 0.0, 1.0);
}

float fadeOf(LightRecord light, float away) { // as Scene3D/volumes.glsl
    if (light.reach.x <= 0.0) {
        return 1.0;
    }
    float share = away / light.reach.x;
    float left = clamp(1.0 - share * share * share * share, 0.0, 1.0);
    return left * left;
}
// Metres; the tangent of the half angle of parallel light; 0 = without size.
float sizeOf(LightRecord light) {
    if (int(light.position.w) == LightArea) {
        return length(light.across.xyz + light.up.xyz);
    }
    return int(light.shadow.y) == 0 ? 0.0 : light.shadow.w; // a hard shadow
}
bool canBeMet(LightRecord light) { return light.reach.y > 0.5 && sizeOf(light) > 0.0; }

float chanceOf(LightRecord light, vec3 p, vec3 n) {
    float bright = luminance(light.color.rgb);
    if (int(light.position.w) == LightParallel) {
        return n == vec3(0.0) ? bright : bright * clamp(dot(n, -light.direction.xyz) + sizeOf(light), 0.0, 1.0);
    }
    vec3 d = light.position.xyz - p;
    float square = dot(d, d);
    float away = max(sqrt(square), 1e-4);
    return bright * falloffOf(light, d / away, square) * fadeOf(light, away) * upTo(n, d / away, away, sizeOf(light));
}
float chanceOf(Emitter e, vec3 p, vec3 n) {
    vec3 d = e.ball.xyz - p;
    float square = dot(d, d);
    float away = max(sqrt(square), 1e-4);
    return e.power / Pi / max(square, max(e.ball.w * e.ball.w, 1e-8)) * upTo(n, d / away, away, e.ball.w);
}
float skyChance() { return path.sky.x == 0 ? 0.0 : skyTree[0] * Pi / (2.0 * float(SkyCells * SkyCells)) * luminance(camera.environment.rgb); }

// --- the environment ---------------------------------------------------------------

vec2 skyUv(vec3 way) {
    vec3 d = mat3(camera.environmentFromWorld) * way;
    return vec2(atan(d.x, -d.z) / (2.0 * Pi) + 0.5, acos(clamp(d.y, -1.0, 1.0)) / Pi);
}
vec3 skyAt(vec2 uv) { return max(textureLod(environmentPicture, uv, 0.0).rgb, 0.0) * camera.environment.rgb; }
int levelAt(int level) { return ((1 << (2 * level)) - 1) / 3; }
float skyPdf(vec2 uv) {
    ivec2 cell = min(ivec2(uv * float(SkyCells)), ivec2(SkyCells - 1));
    float share = skyTree[levelAt(SkyLevels) + cell.y * SkyCells + cell.x] / max(skyTree[0], 1e-30);
    return share * float(SkyCells * SkyCells) / (2.0 * Pi * Pi * max(sin(Pi * uv.y), 1e-6));
}
vec3 aimAtSky(vec2 r, out float pdf) {
    ivec2 cell = ivec2(0);
    for (int level = 1; level <= SkyLevels; ++level) {
        cell *= 2;
        int row = levelAt(level) + cell.y * (1 << level) + cell.x;
        int below = row + (1 << level);
        float w[4] = float[4](skyTree[row], skyTree[row + 1], skyTree[below], skyTree[below + 1]);
        float left = (w[0] + w[2]) / max(w[0] + w[1] + w[2] + w[3], 1e-30);
        int x = r.x < left ? 0 : 1;
        r.x = x == 0 ? r.x / left : (r.x - left) / (1.0 - left);
        float top = w[x] / max(w[x] + w[x + 2], 1e-30);
        int y = r.y < top ? 0 : 1;
        r.y = y == 0 ? r.y / top : (r.y - top) / (1.0 - top);
        r = min(r, vec2(0.999999));
        cell += ivec2(x, y);
    }
    vec2 uv = (vec2(cell) + r) / float(SkyCells);
    pdf = skyPdf(uv);
    float around = (uv.x - 0.5) * 2.0 * Pi;
    float sine = sin(Pi * uv.y);
    return normalize(transpose(mat3(camera.environmentFromWorld)) * vec3(sine * sin(around), cos(Pi * uv.y), -sine * cos(around)));
}

// --- one light -----------------------------------------------------------------------

mat3 frameOf(vec3 n) { // z = n
    float s = n.z >= 0.0 ? 1.0 : -1.0;
    float a = -1.0 / (s + n.z);
    float b = n.x * n.y * a;
    return mat3(vec3(1.0 + s * n.x * n.x * a, s * b, -s * n.x), vec3(b, s + n.y * n.y * a, -n.y), n);
}
vec3 inCone(vec3 axis, float narrow, vec2 r) { // narrow: 1 - cosine of its edge
    float up = 1.0 - r.x * narrow;
    float out_ = sqrt(max(1.0 - up * up, 0.0));
    return frameOf(axis) * vec3(out_ * cos(2.0 * Pi * r.y), out_ * sin(2.0 * Pi * r.y), up);
}
float narrowOf(float sineSquare) { return sineSquare / (1.0 + sqrt(max(1.0 - sineSquare, 0.0))); }

Aim aimAt(LightRecord light, vec3 p, vec2 r) {
    Aim aim;
    aim.casts = light.reach.y > 0.5;
    aim.pdf = 0.0;
    int kind = int(light.position.w);
    float size = sizeOf(light);
    if (kind == LightParallel) {
        aim.way = -light.direction.xyz;
        aim.far = 1e30;
        aim.light = light.color.rgb * Pi;
        if (size > 0.0) {
            float square = size * size / (1.0 + size * size);
            float narrow = narrowOf(square);
            aim.way = inCone(aim.way, narrow, r);
            aim.pdf = 1.0 / (2.0 * Pi * narrow);
            aim.light = light.color.rgb / square / aim.pdf;
        }
        return aim;
    }
    vec3 d = light.position.xyz - p;
    float square = max(dot(d, d), 1e-8);
    float away = sqrt(square);
    aim.way = d / away;
    aim.far = away;
    float fade = fadeOf(light, away);
    if (kind == LightArea) {
        vec3 to = d + light.across.xyz * (2.0 * r.x - 1.0) + light.up.xyz * (2.0 * r.y - 1.0);
        float there = max(dot(to, to), 1e-8);
        aim.far = sqrt(there);
        aim.way = to / aim.far;
        float cosine = dot(-aim.way, light.direction.xyz);
        aim.pdf = cosine > 1e-6 ? there / (cosine * light.reach.z) : 0.0;
        aim.light = aim.pdf > 0.0 ? light.color.rgb * fade * Pi / light.reach.z / aim.pdf : vec3(0.0);
        return aim;
    }
    float cone = falloffOf(light, aim.way, square) * max(square, 1e-4);
    aim.light = light.color.rgb * cone * fade * Pi / max(square, 1e-4);
    if (size > 0.0 && away > size * 1.001) {
        float sine = size * size / square;
        float narrow = narrowOf(sine);
        vec3 way = inCone(aim.way, narrow, r);
        float along = dot(way, d);
        aim.far = along - sqrt(max(size * size - (square - along * along), 0.0));
        aim.way = way;
        aim.pdf = 1.0 / (2.0 * Pi * narrow);
        aim.light = light.color.rgb * cone * fade / (size * size) / aim.pdf;
    }
    return aim;
}

// What a ray that met nothing before `far` gets of the lights in its way.
vec3 metLights(Start from, vec3 eye, vec3 way, float far) {
    vec3 sum = vec3(0.0);
    for (int i = 0; i < camera.counts.x; ++i) {
        LightRecord light = lights[i];
        if (!canBeMet(light) || (from.pdf >= Certain && int(light.position.w) != LightArea)) {
            continue;
        }
        int kind = int(light.position.w);
        float size = sizeOf(light);
        vec3 d = light.position.xyz - eye;
        float square = dot(d, d);
        vec3 bright = light.color.rgb;
        float pdf;
        if (kind == LightParallel) {
            float sine = size * size / (1.0 + size * size);
            float narrow = narrowOf(sine);
            if (far < 1e29 || dot(way, -light.direction.xyz) < 1.0 - narrow) {
                continue;
            }
            bright /= sine;
            pdf = 1.0 / (2.0 * Pi * narrow);
        } else if (kind == LightArea) {
            float cosine = dot(-way, light.direction.xyz);
            float t = cosine > 1e-6 ? dot(d, light.direction.xyz) / -cosine : -1.0;
            vec3 on = way * t - d;
            if (t <= 0.0 || t >= far || abs(dot(on, light.across.xyz)) > dot(light.across.xyz, light.across.xyz) ||
                abs(dot(on, light.up.xyz)) > dot(light.up.xyz, light.up.xyz)) {
                continue;
            }
            bright *= Pi / light.reach.z * fadeOf(light, sqrt(square));
            pdf = t * t / (cosine * light.reach.z);
        } else {
            float along = dot(way, d);
            float beside_ = square - along * along;
            if (square <= size * size * 1.002001 || along <= 0.0 || beside_ > size * size || along - sqrt(size * size - beside_) >= far) {
                continue;
            }
            bright *= falloffOf(light, d / sqrt(square), square) * max(square, 1e-4) * fadeOf(light, sqrt(square)) / (size * size);
            pdf = 1.0 / (2.0 * Pi * narrowOf(size * size / square));
        }
        float asked = from.pdf > 0.0 && from.total > 0.0 ? pdf * chanceOf(light, from.at, from.normal) / from.total : 0.0;
        sum += bright * (from.pdf > 0.0 ? from.pdf / (from.pdf + asked) : 1.0);
    }
    return sum;
}

// --- one of all ----------------------------------------------------------------------

float totalAt(vec3 p, vec3 n) {
    float total = skyChance();
    for (int i = 0; i < camera.counts.x; ++i) {
        total += chanceOf(lights[i], p, n);
    }
    for (int i = 0; i < path.counts.y; ++i) {
        total += chanceOf(emitters[i], p, n);
    }
    return total;
}

vec3 sentBy(uint index, uint triangle, vec2 bary) {
    DrawRecord draw = draws[index];
    PathDraw d = pathDraws[index];
    uvec3 at = cornersOf(d, triangle);
    vec2 uv = mixed(vec2Of(d.mesh, d.uvs + at.x * 2u), vec2Of(d.mesh, d.uvs + at.y * 2u), vec2Of(d.mesh, d.uvs + at.z * 2u), bary);
    vec3 sent = draw.emission.rgb * (d.pictures[4] >= 0 ? pictureOf(d, 4, pictureAt(uv), -99.0).rgb : vec3(1.0));
    vec4 base = vec4(0.0, 0.0, 0.0, 1.0);
    if (draw.flags.x == ShadingUnlit || draw.flags.y != AlphaOpaque) {
        vec3 a = vec3Of(d.mesh, at.x * 3u);
        vec3 b = vec3Of(d.mesh, at.y * 3u);
        vec3 c = vec3Of(d.mesh, at.z * 3u);
        bool asks;
        vec3 toProjector;
        base = baseOf(draw, d, mixed(a, b, c, bary), uv, mat3(draw.normal) * cross(b - a, c - a), -99.0, asks, toProjector);
    }
    sent += draw.flags.x == ShadingUnlit ? max(base.rgb, 0.0) : vec3(0.0);
    float alpha = draw.flags.y == AlphaCutout ? (base.a >= draw.emission.w ? 1.0 : 0.0) : clamp(base.a, 0.0, 1.0);
    return sent * alpha;
}

Aim aimAt(Emitter e, vec3 p, vec2 r) {
    uint low = 0u;
    uint high = e.count - 1u;
    while (low < high) {
        uint middle = (low + high) / 2u;
        if (shares[e.first + middle] > r.x) {
            high = middle;
        } else {
            low = middle + 1u;
        }
    }
    float before = low > 0u ? shares[e.first + low - 1u] : 0.0;
    float turn = clamp((r.x - before) / max(shares[e.first + low] - before, 1e-12), 0.0, 1.0);
    float root = sqrt(turn);
    vec2 bary = vec2(root * (1.0 - r.y), root * r.y);
    PathDraw d = pathDraws[e.draw];
    mat4 model = draws[e.draw].model;
    uvec3 at = cornersOf(d, low);
    vec3 a = (model * vec4(vec3Of(d.mesh, at.x * 3u), 1.0)).xyz;
    vec3 b = (model * vec4(vec3Of(d.mesh, at.y * 3u), 1.0)).xyz;
    vec3 c = (model * vec4(vec3Of(d.mesh, at.z * 3u), 1.0)).xyz;
    vec3 to = mixed(a, b, c, bary) - p;
    float square = max(dot(to, to), 1e-10);
    Aim aim;
    aim.far = sqrt(square);
    aim.way = to / aim.far;
    aim.casts = true;
    float cosine = abs(dot(unit(cross(b - a, c - a)), aim.way));
    aim.pdf = cosine > 1e-6 ? square / (cosine * e.area) : 0.0;
    aim.light = aim.pdf > 0.0 ? sentBy(e.draw, low, bary) / aim.pdf : vec3(0.0);
    aim.far *= 0.9995;
    return aim;
}

bool aimAtLight(vec3 p, vec3 n, out Aim aim, out float total) {
    vec2 pick = random2();
    vec2 r = random2();
    total = 0.0;
    float chance = 0.0;
    int chosen = -1; // lights, emitters, the environment
    for (int i = 0; i <= camera.counts.x + path.counts.y; ++i) {
        int e = i - camera.counts.x;
        float c = e < 0 ? chanceOf(lights[i], p, n) : e < path.counts.y ? chanceOf(emitters[e], p, n) : skyChance();
        if (c <= 0.0) {
            continue;
        }
        total += c;
        float share = c / total;
        if (pick.x < share) {
            chosen = i;
            chance = c;
            pick.x /= share;
        } else {
            pick.x = min((pick.x - share) / (1.0 - share), 0.999999);
        }
    }
    if (chosen < 0) {
        return false;
    }
    chance /= total;
    int e = chosen - camera.counts.x;
    if (e < 0) {
        aim = aimAt(lights[chosen], p, r);
        aim.pdf = canBeMet(lights[chosen]) ? aim.pdf : 0.0;
    } else if (e < path.counts.y) {
        aim = aimAt(emitters[e], p, r);
    } else {
        aim.way = aimAtSky(r, aim.pdf);
        aim.far = 1e30;
        aim.casts = path.sky.y != 0;
        aim.light = aim.pdf > 0.0 ? skyAt(skyUv(aim.way)) / aim.pdf : vec3(0.0);
        aim.pdf = aim.casts ? aim.pdf : 0.0;
    }
    aim.small = e < 0 && aim.casts && int(lights[max(chosen, 0)].position.w) != LightArea ? chosen : -1;
    aim.chance = chance;
    aim.light /= chance;
    aim.pdf *= chance;
    return max(aim.light.r, max(aim.light.g, aim.light.b)) > 0.0;
}
