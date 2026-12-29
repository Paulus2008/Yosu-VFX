// The sea at a time (RenderCore/Liquid/OceanWaves.h): three squares of waves that repeat.
// SEA_BINDING: where it is bound. A place at rest goes to place + seaAt(place).

layout(std430, set = 0, binding = SEA_BINDING) SEA_ACCESS buffer Sea { float sea[]; };

const int SeaSquares = 3;
const int SeaSize = 0;  // of `sea`: waves along an edge; 0: there is no sea
const int SeaLevel = 1; // metres
const int SeaCusp = 2;  // foam where the water is pressed together to less than that
const int SeaBlend = 3; // metres at the sides of a liquid where it becomes the sea
const int SeaLengths = 4; // of the squares; then how fast their flow dies away, 1 / m
const int SeaVaried = SeaLengths + 2 * SeaSquares; // 0: the squares repeat, 1: nobody sees that they do
const int SeaMaps = 32;
const int SeaFloats = 6; // way and velocity

int seaSize() { return int(sea[SeaSize]); }
int seaRough() { return findMSB(seaSize()); } // the last of the maps, one place large
// Halves of a square lie behind each other.
int seaMap(int square, int level) {
    int n = seaSize();
    int whole = (4 * n * n - 1) / 3;
    int rest = n >> level;
    return SeaMaps + SeaFloats * (square * whole + whole - (4 * rest * rest - 1) / 3);
}
int seaCell(int square, int level, ivec2 p) {
    int n = seaSize() >> level;
    p &= n - 1;
    return seaMap(square, level) + SeaFloats * (p.y * n + p.x);
}

struct SeaPlace {
    vec3 way;
    vec3 speeds[SeaSquares]; // of the squares, at the surface
};
void addSea(int square, int level, vec2 turns, float share, inout SeaPlace to) {
    float n = float(seaSize() >> level);
    vec2 q = turns * n - 0.5 * (1.0 - 1.0 / float(1 << level)); // the middle of what a place of a rougher map stands for
    vec2 b = floor(q);
    vec2 t = q - b;
    for (int i = 0; i < 4; ++i) {
        ivec2 o = ivec2(i & 1, i >> 1);
        float w = share * (o.x == 1 ? t.x : 1.0 - t.x) * (o.y == 1 ? t.y : 1.0 - t.y);
        int c = seaCell(square, level, ivec2(b) + o);
        to.way += w * vec3(sea[c], sea[c + 1], sea[c + 2]);
        to.speeds[square] += w * vec3(sea[c + 3], sea[c + 4], sea[c + 5]);
    }
}
float seaEven(ivec2 p, uint seed) { // 0 to 1
    uvec2 q = uvec2(p) * uvec2(1597334677u, 3812015801u) ^ uvec2(seed * 2246822519u);
    uint n = (q.x ^ q.y) * 1597334677u;
    n = (n ^ (n >> 15)) * 2246822519u;
    return float((n ^ (n >> 13)) >> 8) / 16777216.0;
}
float seaNoise(vec2 q, uint seed) { // 0 to 1, smooth
    vec2 b = floor(q);
    vec2 t = q - b;
    t = t * t * t * (t * (t * 6.0 - 15.0) + 10.0);
    ivec2 c = ivec2(b);
    return mix(mix(seaEven(c, seed), seaEven(c + ivec2(1, 0), seed), t.x), mix(seaEven(c + ivec2(0, 1), seed), seaEven(c + ivec2(1, 1), seed), t.x), t.y);
}
// How much rougher than on the whole the wind makes the shorter waves there.
float seaGust(vec2 place) {
    return 1.0 + sea[SeaVaried] * (0.6 * (seaNoise(place / 370.0, 91u) - 0.5) + 0.5 * (seaNoise(place / 113.0, 92u) - 0.5));
}
void addLevels(int square, float level, vec2 turns, float share, inout SeaPlace to) {
    int low = int(level);
    float t = level - float(low);
    addSea(square, low, turns, share * (1.0 - t), to);
    if (t > 0.0) {
        addSea(square, min(low + 1, seaRough()), turns, share * t, to);
    }
}
// `spacing`: metres between who asks: shorter waves they do not see.
SeaPlace seaAt(vec2 place, float spacing) {
    SeaPlace to;
    to.way = vec3(0.0);
    for (int s = 0; s < SeaSquares; ++s) {
        to.speeds[s] = vec3(0.0);
        float length_ = sea[SeaLengths + s];
        float level = clamp(log2(max(spacing * float(seaSize()) / length_, 1.0)), 0.0, float(seaRough()));
        vec2 turns = fract(place / length_);
        if (sea[SeaVaried] <= 0.0) {
            addLevels(s, level, turns, 1.0, to);
            continue;
        }
        // Another part of the square from region to region; between two both, with as much
        // energy as one of them has.
        float share = s == 0 ? 1.0 : seaGust(place);
        float region = 9.0 * sea[SeaVaried] * seaNoise(place / (2.0 * length_), uint(s) + 1u);
        float next = smoothstep(0.0, 1.0, fract(region));
        int which = int(region);
        for (int i = 0; i < 2; ++i) {
            float w = i == 0 ? cos(1.5707963 * next) : sin(1.5707963 * next);
            if (w > 1e-4) {
                ivec2 k = ivec2(which + i, s);
                addLevels(s, level, fract(turns + vec2(seaEven(k, 7u), seaEven(k, 8u))), w * share, to);
            }
        }
    }
    return to;
}
// What is above a place of the world now: where that was at rest.
vec2 seaOrigin(vec2 place, float spacing) {
    vec2 q = place;
    for (int i = 0; i < 6; ++i) {
        q = place - seaAt(q, spacing).way.xz;
    }
    return q;
}
SeaPlace seaOver(vec2 place, float spacing) { return seaAt(seaOrigin(place, spacing), spacing); }
float seaHeight(vec2 place, float spacing) { return sea[SeaLevel] + seaOver(place, spacing).way.y; }
vec3 seaSpeed(SeaPlace s, float y) {
    float deep = min(y - sea[SeaLevel] - s.way.y, 0.0);
    vec3 speed = vec3(0.0);
    for (int i = 0; i < SeaSquares; ++i) {
        speed += s.speeds[i] * exp(sea[SeaLengths + SeaSquares + i] * deep);
    }
    return speed;
}
