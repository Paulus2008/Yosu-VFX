// Lists of numbers of a render, set 0 binding 9: which lights reach a part of the
// picture, which volumes lie behind a tile of it, where a volume keeps its light.
// Included after scene.glsl. Scene3D/Render/SceneClusters.h makes them.

const ivec3 Clusters = ivec3(16, 9, 24); // tiles across and down, slices of the logarithm of the distance

layout(std430, set = 0, binding = 9) readonly buffer Lists { uint lists[]; };

struct Range {
    int first;
    int count;
    bool listed; // else the numbers themselves
};
int entryOf(Range range, int i) { return range.listed ? int(lists[range.first + i]) : range.first + i; }

ivec2 tileOf(vec2 pixel) { return clamp(ivec2(pixel * camera.size.zw * vec2(Clusters.xy)), ivec2(0), Clusters.xy - 1); }

// The lights that reach a point the camera sees.
Range lightsAt(vec3 world) {
    int base = camera.display.y;
    if (base < 0) {
        return Range(0, camera.counts.x, false);
    }
    vec4 clip = camera.viewProjection * vec4(world, 1.0);
    vec2 ndc = clip.xy / max(clip.w, 1e-6) * 0.5 + 0.5;
    ivec2 tile = clamp(ivec2(ndc * vec2(Clusters.xy)), ivec2(0), Clusters.xy - 1);
    int slice = clamp(int((log2(max(clip.w, 1e-6)) - camera.slices.x) * camera.slices.y), 0, Clusters.z - 1);
    int at = base + 2 * ((slice * Clusters.y + tile.y) * Clusters.x + tile.x);
    return Range(int(lists[at]), int(lists[at + 1]), true);
}
