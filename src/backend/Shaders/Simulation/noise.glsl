// Random numbers and noise that are the same for the same numbers on every GPU.

uint scramble(uint v) {
    uint state = v * 747796405u + 2891336453u;
    uint word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
    return (word >> 22u) ^ word;
}
// 0..1, the same for the same three numbers.
float randomOf(uint seed, uint index, uint channel) {
    return float(scramble(scramble(scramble(seed) ^ index) ^ channel) >> 8u) / 16777216.0;
}

// Gradient noise (three values at once) and its curl: a flow without sources.
vec3 gradientOf(ivec3 cell, uint channel) {
    uint h = scramble(uint(cell.x) + scramble(uint(cell.y) + scramble(uint(cell.z) + scramble(channel))));
    return vec3(h & 1023u, (h >> 10u) & 1023u, (h >> 20u) & 1023u) / 511.5 - 1.0;
}
float noiseOf(vec3 p, uint channel) {
    ivec3 cell = ivec3(floor(p));
    vec3 t = p - vec3(cell);
    vec3 s = t * t * t * (t * (t * 6.0 - 15.0) + 10.0);
    float corner[8];
    for (int i = 0; i < 8; ++i) {
        ivec3 o = ivec3(i & 1, (i >> 1) & 1, i >> 2);
        corner[i] = dot(gradientOf(cell + o, channel), t - vec3(o));
    }
    vec4 x = mix(vec4(corner[0], corner[2], corner[4], corner[6]), vec4(corner[1], corner[3], corner[5], corner[7]), s.x);
    vec2 y = mix(x.xz, x.yw, s.y);
    return mix(y.x, y.y, s.z);
}
// Two moments of the noise blended, so it changes without drifting.
float turningNoise(vec3 p, float time, uint channel) {
    float step0 = floor(time);
    float t = time - step0;
    t = t * t * (3.0 - 2.0 * t);
    uint at = uint(int(step0)) * 3u + channel;
    return mix(noiseOf(p, at), noiseOf(p, at + 3u), t);
}
vec3 potentialOf(vec3 p, float time) {
    return vec3(turningNoise(p, time, 0u), turningNoise(p + 37.7, time, 1u), turningNoise(p - 71.3, time, 2u));
}
vec3 curlNoise(vec3 p, float time) {
    const float H = 0.05;
    vec3 dx = potentialOf(p + vec3(H, 0, 0), time) - potentialOf(p - vec3(H, 0, 0), time);
    vec3 dy = potentialOf(p + vec3(0, H, 0), time) - potentialOf(p - vec3(0, H, 0), time);
    vec3 dz = potentialOf(p + vec3(0, 0, H), time) - potentialOf(p - vec3(0, 0, H), time);
    return vec3(dy.z - dz.y, dz.x - dx.z, dx.y - dy.x) / (2.0 * H);
}
vec3 turbulence(vec3 p, float frequency, float time, int octaves) {
    vec3 sum = vec3(0.0);
    float share = 1.0;
    float total = 0.0;
    for (int i = 0; i < octaves; ++i) {
        sum += share * curlNoise(p * frequency, time);
        total += share;
        frequency *= 2.0;
        time *= 1.5;
        share *= 0.5;
    }
    return sum / total;
}
