// Light that water bends on its way to a surface: what makes the bright lines below waves
// and the spot behind a drop. The way from a point to a small light is searched among all
// that are refracted (Newton's method; the ray and two neighbours tell how it turns). There
// may be several: one is found by chance, and how often it takes to find the same one again
// stands for its chance (Zeltner, Georgiev, Jakob 2020, Specular Manifold Sampling).
// Large lights and the sky are met by paths themselves.

const int MostCrossings = 4; // surfaces of water on the way
const int MostTurns = 12;    // of the search
const int MostTrials = 12;
const float Beside = 1e-3;   // the neighbours, radians

struct Bent {
    vec3 from[3]; // the ray behind the last surface and its neighbours
    vec3 way[3];
    vec3 open;    // what gets through
};

bool isWater(uint index) { return !isParticle(index) && draws[index].water.x > 0.0; }

bool throughWater(vec3 eye, vec3 way[3], out Bent bent) {
    bent.from = vec3[3](eye, eye, eye);
    bent.way = way;
    bent.open = vec3(1.0);
    bool leaves = false;
    for (int i = 0; i < MostCrossings; ++i) {
        Hit hit;
        if (!seen(bent.from[0], bent.way[0], 0.0, 1e30, false, false, hit) || !isWater(hit.draw)) {
            break;
        }
        DrawRecord draw = draws[hit.draw];
        PathDraw d = pathDraws[hit.draw];
        uvec3 at = cornersOf(d, hit.triangle);
        vec3 corner[3];
        vec3 normal[3];
        for (int c = 0; c < 3; ++c) {
            corner[c] = (draw.model * vec4(vec3Of(d.mesh, at[c] * 3u), 1.0)).xyz;
            normal[c] = unit(mat3(draw.normal) * vec3Of(d.mesh, d.normals + at[c] * 3u));
        }
        vec3 e1 = corner[1] - corner[0];
        vec3 e2 = corner[2] - corner[0];
        vec3 plane = cross(e1, e2);
        float side = dot(plane, bent.way[0]) < 0.0 ? 1.0 : -1.0;
        for (int r = 0; r < 3; ++r) { // the neighbours on the same plane
            float slope = dot(plane, bent.way[r]);
            if (slope * side >= 0.0) {
                return false;
            }
            vec3 p = bent.from[r] + bent.way[r] * (dot(corner[0] - bent.from[r], plane) / slope);
            vec3 in_ = p - corner[0];
            vec2 bary = vec2(dot(cross(in_, e2), plane), dot(cross(e1, in_), plane)) / dot(plane, plane);
            vec3 n = normalize(mixed(normal[0], normal[1], normal[2], bary)) * side;
            vec3 on = refract(bent.way[r], n, side > 0.0 ? 1.0 / draw.glass.y : draw.glass.y);
            if (dot(on, on) < 0.5) {
                return false;
            }
            if (r == 0) {
                float foam = foamOf(draw, d, at, hit.bary);
                float cosine = side > 0.0 ? -dot(bent.way[0], n) : -dot(on, n);
                bent.open *= (1.0 - fresnel(vec3(dielectricOf(draw.glass.y)), cosine)) * (1.0 - foam);
                float index = draw.glass.y * draw.glass.y; // light is denser in water
                bent.open *= side < 0.0 ? throughBody(bodyOf(draw, foam), 0.0, hit.t, hit.t) * index : vec3(1.0 / index);
                p = beside(p, -unit(plane) * side);
            }
            bent.from[r] = p;
            bent.way[r] = on;
        }
        leaves = side < 0.0;
    }
    return leaves;
}

// From `p` to a light, starting to look along `way`; `r`: where on it. `part`: what
// arrives, of a surface that faces it.
bool wayTo(vec3 p, LightRecord light, vec2 r, inout vec3 way, out vec3 part) {
    bool parallel = int(light.position.w) == LightParallel;
    float size = sizeOf(light);
    vec3 sun = parallel && size > 0.0 ? inCone(-light.direction.xyz, narrowOf(size * size / (1.0 + size * size)), r) : -light.direction.xyz;
    vec2 disc = sqrt(r.x) * size * vec2(cos(2.0 * Pi * r.y), sin(2.0 * Pi * r.y));
    float before = 1e30;
    vec3 last = way;
    vec2 turn = vec2(0.0);
    for (int i = 0; i < MostTurns; ++i) {
        mat3 frame = frameOf(way);
        Bent bent;
        bool there = throughWater(p, vec3[3](way, normalize(way + frame[0] * Beside), normalize(way + frame[1] * Beside)), bent);
        vec3 d = parallel ? sun : light.position.xyz - bent.from[0];
        float away = parallel ? 1.0 : length(d);
        vec3 to = d / away;
        vec2 miss[3];
        if (there) { // on the plane through the light, in shares of the distance
            mat3 across = frameOf(to);
            for (int n = 0; n < 3; ++n) {
                float along = dot(bent.way[n], to);
                there = there && along > 0.05;
                vec3 from = parallel ? vec3(0.0) : bent.from[n] - light.position.xyz;
                vec3 at = from + bent.way[n] * ((parallel ? 1.0 : -dot(from, to)) / along);
                miss[n] = (vec2(dot(at, across[0]), dot(at, across[1])) - (parallel ? vec2(0.0) : disc)) / away;
            }
        }
        float off = there ? length(miss[0]) : 1e30;
        if (off > before * 1.5 || !there) { // too far: half the way back
            if (i == 0 || dot(turn, turn) < 1e-8) {
                return false;
            }
            turn *= 0.5;
        } else {
            mat2 m = mat2((miss[1] - miss[0]) / Beside, (miss[2] - miss[0]) / Beside);
            float det = determinant(m);
            if (off < 2e-5) {
                float given = Pi * (parallel ? 1.0 : falloffOf(light, to, away * away) * fadeOf(light, away));
                part = light.color.rgb * bent.open * given / max(abs(det), 1e-3);
                part *= max(part.r, max(part.g, part.b)) > 0.0 ? reaches(bent.from[0], bent.way[0], parallel ? 1e30 : away - size) : vec3(0.0);
                return part != vec3(0.0);
            }
            if (abs(det) < 1e-9) {
                return false;
            }
            turn = -(inverse(m) * miss[0]);
            turn *= min(1.0, 0.3 / max(length(turn), 1e-6));
            before = off;
            last = way;
        }
        mat3 from = frameOf(last);
        way = normalize(last + from[0] * turn.x + from[1] * turn.y);
    }
    return false;
}

vec3 caustic(Point p, Lobes lobes, Aim aim) {
    const float Around = 0.3; // 1 - cosine of where to start to look
    LightRecord light = lights[aim.small];
    vec3 start = beside(p.origin, p.facet);
    vec2 r = random2();
    vec3 way = inCone(aim.way, Around, random2());
    vec3 part;
    if (!wayTo(start, light, r, way, part) || dot(way, p.facet) <= 0.0) {
        return vec3(0.0);
    }
    float trials = 1.0;
    for (; trials < float(MostTrials); trials += 1.0) {
        vec3 again = inCone(aim.way, Around, random2());
        vec3 other;
        if (wayTo(start, light, r, again, other) && distance(again, way) < 2e-3) {
            break;
        }
    }
    float pdf;
    return part * reflectance(p, lobes, way, pdf) * trials / aim.chance;
}
