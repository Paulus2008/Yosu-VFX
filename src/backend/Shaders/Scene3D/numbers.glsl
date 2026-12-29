// The layers a deep sample carries besides colour and distance (Deep/DeepImage.h,
// DeepNumbers). What is None is not known.

const uint None = 0xFFFFFFFFu;
struct Numbers {
    uint normal;   // in the world, as an octahedron, two times 16 bit
    uint velocity; // pixels until the next frame, right and up, two halves
    uint position[3]; // in the world, metres
};

vec2 foldedOf(vec3 n) {
    vec2 p = n.xy / (abs(n.x) + abs(n.y) + abs(n.z));
    return n.z >= 0.0 ? p : (1.0 - abs(p.yx)) * vec2(p.x >= 0.0 ? 1.0 : -1.0, p.y >= 0.0 ? 1.0 : -1.0);
}
vec3 unfolded(vec2 p) {
    vec3 n = vec3(p, 1.0 - abs(p.x) - abs(p.y));
    float back = max(-n.z, 0.0);
    n.xy += vec2(n.x >= 0.0 ? -back : back, n.y >= 0.0 ? -back : back);
    return normalize(n);
}
uint packedNormal(vec2 folded) {
    uint bits = packSnorm2x16(folded);
    return bits == None ? 0xFFFEFFFFu : bits;
}
