// What is finer than a mesh and its pictures: here rock (SurfaceRock), in water.glsl waves and foam. Nothing repeats, and what is smaller
// than `footprint`, the metres a pixel sees there, turns into roughness instead of noise.
// Included after scene.glsl, by the rasteriser and by paths.

float detailHash(ivec3 p) { // 0 to 1
    uvec3 q = uvec3(p) * uvec3(1597334677u, 3812015801u, 2798796415u);
    uint n = (q.x ^ q.y ^ q.z) * 1597334677u;
    n = (n ^ (n >> 15)) * 2246822519u;
    return float((n ^ (n >> 13)) >> 8) / 16777216.0;
}
vec4 detailNoise(vec3 p) { // -1 to 1, and its slope
    vec3 b = floor(p);
    vec3 t = p - b;
    vec3 u = t * t * t * (t * (t * 6.0 - 15.0) + 10.0);
    vec3 du = 30.0 * t * t * (t * (t - 2.0) + 1.0);
    ivec3 c = ivec3(b);
    float v[8];
    for (int i = 0; i < 8; ++i) {
        v[i] = detailHash(c + ivec3(i & 1, (i >> 1) & 1, i >> 2));
    }
    float k1 = v[1] - v[0], k2 = v[2] - v[0], k3 = v[4] - v[0];
    float k4 = v[0] - v[1] - v[2] + v[3], k5 = v[0] - v[2] - v[4] + v[6], k6 = v[0] - v[1] - v[4] + v[5];
    float k7 = -v[0] + v[1] + v[2] - v[3] + v[4] - v[5] - v[6] + v[7];
    float value = v[0] + k1 * u.x + k2 * u.y + k3 * u.z + k4 * u.x * u.y + k5 * u.y * u.z + k6 * u.z * u.x + k7 * u.x * u.y * u.z;
    vec3 slope = du * vec3(k1 + k4 * u.y + k6 * u.z + k7 * u.y * u.z, k2 + k5 * u.z + k4 * u.x + k7 * u.z * u.x, k3 + k6 * u.x + k5 * u.y + k7 * u.x * u.y);
    return vec4(2.0 * value - 1.0, 2.0 * slope);
}
// How much of waves of a length is seen, the rest makes the surface rougher.
float detailSeen(float length_, float footprint) { return smoothstep(1.0, 4.0, length_ / max(footprint, 1e-6)); }
float rougherBy(float roughness, float slopes) { // squared slopes nobody sees one by one
    float a = roughness * roughness;
    return min(sqrt(sqrt(a * a + 2.0 * slopes)), 1.0);
}

// Weathered rock: gullies the rain has cut, layers that lie, cracks between blocks, grain; in the space of the body, in metres.
void addRock(DrawRecord draw, vec3 position, float footprint, float side, inout vec3 normal, inout vec3 base, inout float roughness) {
    float size = draw.rock.y; // metres
    float strength = draw.rock.x;
    if (size <= 0.0 || strength <= 0.0) {
        return;
    }
    mat3 axes = mat3(normalize(draw.model[0].xyz), normalize(draw.model[1].xyz), normalize(draw.model[2].xyz));
    vec3 p = (position - draw.model[3].xyz) * axes;
    vec4 bend = detailNoise(p / (2.3 * size));
    p += 0.35 * size * bend.yzw / 2.0;
    vec3 slope = vec3(0.0);
    float lost = 0.0;
    float cavity = 0.0;
    float tone = 0.4 * bend.x;
    float length_ = size;
    float height = 0.085 * size;
    for (int i = 0; i < 11 && height > 1e-5; ++i) {
        vec3 squash = i < 2 ? vec3(1.0, 0.4, 1.0) : i < 5 ? vec3(0.8, 2.6, 0.8) : vec3(1.0, 1.4, 1.0); // gullies run down, layers are wide and thin
        vec4 n = detailNoise(p * squash / length_ + float(i) * 17.31);
        n.yzw *= squash / length_;
        float seen = detailSeen(length_ / max(squash.y, 1.0), footprint);
        // Even ones: edges that stand out; odd ones: cracks that cut in.
        float ridge = 1.0 - abs(n.x);
        float cut = (i & 1) == 0 ? 1.0 : -1.0;
        float steep = 2.0 * ridge;
        vec3 way = -cut * sign(n.x) * steep * n.yzw * height;
        slope += seen * way;
        float each = ridge * ridge - 0.45;
        cavity += seen * max(-cut * each, -0.3) * (0.55 / (1.0 + 0.35 * float(i)));
        tone += seen * n.x * 0.35 / (1.0 + 0.5 * float(i));
        lost += (1.0 - seen) * 0.10 * height * height / (length_ * length_) * max(squash.y * squash.y, 1.0);
        length_ *= 0.47;
        height *= 0.45;
    }
    slope = axes * slope * strength;
    vec3 n = normal * side;
    slope -= dot(slope, n) * n;
    float most = 2.2; // a wall in the shadow of its own cracks, but never turned over
    slope *= most / (most + length(slope));
    normal = normalize(n - slope) * side;
    base *= clamp(1.0 - strength * 0.85 * max(cavity, 0.0), 0.12, 1.0) * clamp(1.0 + strength * 0.42 * tone, 0.4, 1.7);
    base *= mix(vec3(1.0), vec3(1.10, 0.99, 0.86), clamp(strength * tone, -1.0, 1.0));
    roughness = rougherBy(clamp(roughness + 0.12 * strength * cavity, 0.0, 1.0), strength * strength * lost);
}
