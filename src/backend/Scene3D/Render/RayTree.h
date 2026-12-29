#pragma once

#include <array>
#include <cstdint>
#include <vector>

struct MeshData;

// A tree of boxes over things, for rays where the GPU has no trees of its own
// (Shaders/PathTracing/rays.glsl walks it). Split where the surface area heuristic says
// a ray has the least to do; built on all cores.
class RayTree final {
public:
    struct Box {
        std::array<float, 3> low;
        std::array<float, 3> high;
    };
    // Two children with their boxes. A child below 0 is a leaf: ~(first * 8 + count - 1)
    // of `order`.
    struct Node {
        std::array<float, 3> low0;
        std::int32_t child0;
        std::array<float, 3> high0;
        std::int32_t child1;
        std::array<float, 3> low1;
        float unused0;
        std::array<float, 3> high1;
        float unused1;
    };
    static_assert(sizeof(Node) == 64, "layout of the nodes in rays.glsl");

    // Of the trees of the bodies and the one above them; together the stack of the shader.
    static constexpr int MostDepthOfTriangles = 40;
    static constexpr int MostDepthOfBodies = 23;

    // `leaf`: most things in one (at most 8).
    static RayTree build(const std::vector<Box>& boxes, int leaf, int mostDepth);

    std::vector<Node> nodes; // the first is the root; none: nothing is there
    std::vector<std::uint32_t> order;

    int depth() const; // for tests
};

// The box of every triangle of a range of indices.
std::vector<RayTree::Box> triangleBoxes(const MeshData& mesh, std::uint32_t firstIndex, std::uint32_t indices);
