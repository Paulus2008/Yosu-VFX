// Numbers that fill a pixel evenly: Sobol points in pairs, shuffled and scrambled anew
// for every pixel and pair (Burley 2020, Practical Hash-based Owen Scrambling).

uint randomSeed;
uint randomIndex;
uint randomPair;

uint hashOf(uint x) {
    x ^= x >> 16;
    x *= 0x7feb352du;
    x ^= x >> 15;
    x *= 0x846ca68bu;
    return x ^ (x >> 16);
}
uint scrambled(uint x, uint seed) { // of the reversed bits
    x += seed;
    x ^= x * 0x6c50b47cu;
    x ^= x * 0xb82f1e52u;
    x ^= x * 0xc7afe638u;
    return x ^ (x * 0x8d22f6e6u);
}
uint sobolSecond(uint index) {
    uint result = 0u;
    for (uint v = 0x80000000u; index != 0u; index >>= 1, v ^= v >> 1) {
        result ^= (index & 1u) != 0u ? v : 0u;
    }
    return result;
}
float shareOf(uint bits) { return float(bits >> 8) * (1.0 / 16777216.0); } // below 1

void startRandom(uvec2 pixel, uint moment, uint index) { // each moment fills a pixel by itself
    randomSeed = hashOf(pixel.x + hashOf(pixel.y + hashOf(moment + 0x9e3779b9u)));
    randomIndex = index;
    randomPair = 0u;
}
vec2 random2() {
    uint seed = hashOf(randomSeed + ++randomPair * 0x9e3779b9u);
    uint index = bitfieldReverse(scrambled(bitfieldReverse(randomIndex), seed));
    uint x = bitfieldReverse(scrambled(index, hashOf(seed ^ 0xa511e9b3u)));
    uint y = bitfieldReverse(scrambled(bitfieldReverse(sobolSecond(index)), hashOf(seed ^ 0x63d83595u)));
    // `x`: the first Sobol number is the index with its bits reversed.
    return vec2(shareOf(x), shareOf(y));
}
// Whether a ray sees a surface that is there in part: even over the samples of a
// pixel, whatever the order in which its surfaces are met, and each for itself.
float randomOf(uint draw, uint triangle) {
    uint seed = hashOf(randomSeed ^ hashOf(draw * 0x9e3779b9u + hashOf(triangle + randomPair * 0x9e3779b9u)));
    uint index = bitfieldReverse(scrambled(bitfieldReverse(randomIndex), seed));
    return shareOf(bitfieldReverse(scrambled(index, hashOf(seed ^ 0xa511e9b3u))));
}
