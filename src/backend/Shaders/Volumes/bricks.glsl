// Where the cells of a volume lie (RenderCore/Volumes/VolumeState.h): a table with an
// entry for every brick of 8^3 cells of its domain, and atlases that hold those bricks
// alone in which there is something. An entry is the place of its brick in them; 0: it is
// not there. Place 0 of an atlas is empty, so what is not there reads as nothing.
// A step ends with a mark at what there is to see: a half more, or -1 where there is no
// brick, says that this one or one next to it holds something. What light and sight go
// through thus depends on what is in a volume alone, not on the air kept round it.
//
// FX_BRICK_SAMPLER: a linear sampler for textures without one of their own.

const int Brick = 8;
const int AtlasBits = 6;     // bricks of an atlas across and down, as a power of two
const int BrickGroups = 256; // of a dispatch along x, one a brick

// The buffer with the lists of them: a head, then rows.
struct BrickHead {
    uint used;
    int spares;    // places given back; below 0 while they are given out
    uint given;    // places that were ever in use
    uint lost;     // bricks there was no room for
    uvec4 all;     // workgroups, one a brick
    uvec4 newOnes; // the same; w: how many
    ivec4 low;     // the box round those that hold something, bricks
    ivec4 high;    // not in it any more
};
struct BrickRow {
    uint brick; // of the n-th in use: where it is in the domain,
    uint slot;  // and in the atlases
    uint spare; // places that were given back
    uint fresh; // places given out by the last update
};

uint packedBrick(ivec3 brick) { return uint(brick.x) | (uint(brick.y) << 10) | (uint(brick.z) << 20); }
ivec3 unpackedBrick(uint value) { return ivec3(value & 1023u, (value >> 10) & 1023u, value >> 20); }
ivec3 atlasOf(int slot, ivec3 p) {
    slot = max(slot, 0);
    int most = (1 << AtlasBits) - 1;
    return ivec3(slot & most, (slot >> AtlasBits) & most, slot >> (2 * AtlasBits)) * Brick + (p & (Brick - 1));
}

#ifdef FX_BRICK_SAMPLER
#define BrickField texture3D
#define BRICK_FIELD(name) sampler3D(name, FX_BRICK_SAMPLER)
#else
#define BrickField sampler3D
#define BRICK_FIELD(name) name
#endif

int slotAt(BrickField table, ivec3 p) { return int(texelFetch(BRICK_FIELD(table), p >> 3, 0).x); } // within the domain
bool isSeen(BrickField table, ivec3 p) { return fract(texelFetch(BRICK_FIELD(table), p >> 3, 0).x) != 0.0 || slotAt(table, p) < 0; }
vec4 cellIn(BrickField table, BrickField field, ivec3 size, ivec3 p) {
    p = clamp(p, ivec3(0), size - 1);
    return texelFetch(BRICK_FIELD(field), atlasOf(slotAt(table, p), p), 0);
}
// Between the middles of the cells round a place (cells).
vec4 mixedIn(BrickField table, BrickField field, ivec3 size, vec3 at) {
    vec3 q = clamp(at, vec3(0.5), vec3(size) - 0.5) - 0.5;
    ivec3 base = ivec3(q);
    // As fine as a sampler mixes, so that the place of a brick in the atlas, another every
    // time, has no part in what comes out.
    vec3 t = floor((q - vec3(base)) * 256.0 + 0.5) / 256.0;
    if (all(lessThan(base & 7, ivec3(7)))) { // all eight in one brick
        int slot = slotAt(table, base);
        return slot <= 0 ? vec4(0.0) : textureLod(BRICK_FIELD(field), (vec3(atlasOf(slot, base)) + t + 0.5) / vec3(textureSize(BRICK_FIELD(field), 0)), 0.0);
    }
    vec4 sum = vec4(0.0);
    for (int i = 0; i < 8; ++i) {
        ivec3 o = ivec3(i & 1, (i >> 1) & 1, i >> 2);
        vec3 w = mix(1.0 - t, t, vec3(o));
        float share = w.x * w.y * w.z;
        sum += share > 0.0 ? share * cellIn(table, field, size, base + o) : vec4(0.0);
    }
    return sum;
}
// How far along a way (cells) the brick round a place ends; `inv`: 1 / way.
float pastBrick(vec3 at, vec3 way, vec3 inv) {
    vec3 low = floor((at + sign(way) * 1e-3) / float(Brick)) * float(Brick);
    vec3 far = max((low - at) * inv, (low + float(Brick) - at) * inv);
    return max(min(far.x, min(far.y, far.z)), 1e-2 / max(abs(way.x), max(abs(way.y), abs(way.z)))); // on it goes, by a hundredth of a cell
}
