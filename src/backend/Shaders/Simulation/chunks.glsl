// Particles in chunks (Simulation/ParticleChunk.h): every number in an array of its own,
// 2^18 places a chunk. Who includes this declares `words`. `base` is the word of the
// first chunk of a system; where only a later one is there, it lies before the buffer
// (the sum wraps back into it). `span`: places in an array.

const uint ChunkShift = 18u;
const uint ChunkPlaces = 1u << ChunkShift;
const uint ChunkStreams = 10u;
const uint StreamAge = 6u;
const uint StreamLife = 7u;
const uint StreamSizeSeed = 8u; // a half float, 16 random bits
const uint StreamColor = 9u;    // RGBA8, rgb as square roots

uint wordOf(uint base, uint span, uint place, uint stream) {
    return base + (place >> ChunkShift) * ChunkPlaces * ChunkStreams + stream * span + (place & (ChunkPlaces - 1u));
}
vec3 threeAt(uint at, uint span) { return uintBitsToFloat(uvec3(words[at], words[at + span], words[at + 2u * span])); }
// xyz and age.
vec4 positionAt(uint base, uint span, uint place) {
    uint at = wordOf(base, span, place, 0u);
    return vec4(threeAt(at, span), uintBitsToFloat(words[at + StreamAge * span]));
}
// xyz and life.
vec4 velocityAt(uint base, uint span, uint place) {
    uint at = wordOf(base, span, place, 3u);
    return vec4(threeAt(at, span), uintBitsToFloat(words[at + (StreamLife - 3u) * span]));
}
