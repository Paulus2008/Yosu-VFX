#include "RayTree.h"

#include "backend/Concurrency/Parallel.h"
#include "backend/Scene3D/Model/MeshData.h"

#include <algorithm>
#include <functional>
#include <limits>
#include <numeric>

namespace {

using Box = RayTree::Box;
using Node = RayTree::Node;

constexpr int Bins = 16;
constexpr float Infinity = std::numeric_limits<float>::max();

Box nothing() { return {{Infinity, Infinity, Infinity}, {-Infinity, -Infinity, -Infinity}}; }
void grow(Box* box, const Box& by) {
    for (std::size_t a = 0; a < 3; ++a) {
        box->low[a] = std::min(box->low[a], by.low[a]);
        box->high[a] = std::max(box->high[a], by.high[a]);
    }
}
float areaOf(const Box& box) {
    const float x = box.high[0] - box.low[0];
    const float y = box.high[1] - box.low[1];
    const float z = box.high[2] - box.low[2];
    return x < 0.0F ? 0.0F : x * y + y * z + z * x;
}
float middleOf(const Box& box, std::size_t axis) { return 0.5F * (box.low[axis] + box.high[axis]); }

class Builder final {
public:
    Builder(const std::vector<Box>& boxes, int leaf, int mostDepth, std::vector<std::uint32_t>* order)
        : boxes_(boxes), leaf_(static_cast<std::uint32_t>(std::clamp(leaf, 1, 8))), mostDepth_(mostDepth), order_(*order) {}

    struct Range {
        std::uint32_t first = 0;
        std::uint32_t count = 0;
        int depth = 1; // of its node
    };
    Box boxOf(const Range& range) const {
        Box box = nothing();
        for (std::uint32_t i = range.first; i < range.first + range.count; ++i) {
            grow(&box, boxes_[order_[i]]);
        }
        return box;
    }

    // A node over `range` and all below it behind `nodes`; ranges for which `later` is true
    // get their node, but nothing in it.
    template <typename Later>
    std::int32_t node(const Range& range, std::vector<Node>* nodes, Later later) {
        const auto at = static_cast<std::int32_t>(nodes->size());
        nodes->emplace_back();
        if (later(range, at)) {
            return at;
        }
        const std::uint32_t left = split(range);
        const std::array<Range, 2> parts{Range{range.first, left, range.depth + 1}, Range{range.first + left, range.count - left, range.depth + 1}};
        std::array<std::int32_t, 2> children{};
        std::array<Box, 2> bounds{};
        for (std::size_t i = 0; i < 2; ++i) {
            if (parts[i].count == 0) { // of a root with a single leaf: a box no ray gets to
                bounds[i] = {{Infinity, Infinity, Infinity}, {Infinity, Infinity, Infinity}};
                children[i] = ~std::int32_t(0);
                continue;
            }
            bounds[i] = boxOf(parts[i]);
            children[i] = parts[i].count <= leaf_ ? ~static_cast<std::int32_t>(parts[i].first * 8 + parts[i].count - 1) : node(parts[i], nodes, later);
        }
        (*nodes)[static_cast<std::size_t>(at)] = {bounds[0].low, children[0], bounds[0].high, children[1], bounds[1].low, 0.0F, bounds[1].high, 0.0F};
        return at;
    }

private:
    // Orders the range so that its first part comes first; how many that are.
    std::uint32_t split(const Range& range) {
        const auto begin = order_.begin() + range.first;
        const auto end = begin + range.count;
        if (range.count <= leaf_) { // only the root
            return range.count;
        }
        Box middles = nothing();
        for (auto it = begin; it != end; ++it) {
            const Box& box = boxes_[*it];
            const std::array<float, 3> m{middleOf(box, 0), middleOf(box, 1), middleOf(box, 2)};
            grow(&middles, {m, m});
        }
        std::size_t axis = 0;
        for (std::size_t a = 1; a < 3; ++a) {
            axis = middles.high[a] - middles.low[a] > middles.high[axis] - middles.low[axis] ? a : axis;
        }
        // Halves keep within the depth, whatever the shapes are.
        int halvings = 1;
        while ((static_cast<std::uint64_t>(leaf_) << halvings) < range.count) {
            ++halvings;
        }
        const float extent = middles.high[axis] - middles.low[axis];
        if (range.depth + halvings < mostDepth_ && extent > 0.0F) {
            const float scale = static_cast<float>(Bins) / extent;
            const float low = middles.low[axis];
            const auto binOf = [&](std::uint32_t i) { return std::clamp(static_cast<int>((middleOf(boxes_[i], axis) - low) * scale), 0, Bins - 1); };
            std::array<Box, Bins> bins;
            bins.fill(nothing());
            std::array<std::uint32_t, Bins> counts{};
            for (auto it = begin; it != end; ++it) {
                const auto bin = static_cast<std::size_t>(binOf(*it));
                grow(&bins[bin], boxes_[*it]);
                ++counts[bin];
            }
            std::array<float, Bins> costs{};
            Box side = nothing();
            std::uint32_t count = 0;
            for (std::size_t i = 0; i + 1 < Bins; ++i) {
                grow(&side, bins[i]);
                count += counts[i];
                costs[i] = areaOf(side) * static_cast<float>(count);
            }
            side = nothing();
            count = 0;
            int best = -1;
            float least = Infinity;
            for (int i = Bins - 1; i > 0; --i) {
                grow(&side, bins[static_cast<std::size_t>(i)]);
                count += counts[static_cast<std::size_t>(i)];
                const float cost = costs[static_cast<std::size_t>(i - 1)] + areaOf(side) * static_cast<float>(count);
                if (count > 0 && count < range.count && cost < least) {
                    least = cost;
                    best = i;
                }
            }
            if (best > 0) {
                return static_cast<std::uint32_t>(std::partition(begin, end, [&](std::uint32_t i) { return binOf(i) < best; }) - begin);
            }
        }
        const std::uint32_t half = range.count / 2;
        std::nth_element(begin, begin + half, end, [&](std::uint32_t a, std::uint32_t b) {
            const float x = middleOf(boxes_[a], axis);
            const float y = middleOf(boxes_[b], axis);
            return x != y ? x < y : a < b;
        });
        return half;
    }

    const std::vector<Box>& boxes_;
    const std::uint32_t leaf_;
    const int mostDepth_;
    std::vector<std::uint32_t>& order_;
};

} // namespace

RayTree RayTree::build(const std::vector<Box>& boxes, int leaf, int mostDepth) {
    RayTree tree;
    if (boxes.empty()) {
        return tree;
    }
    tree.order.resize(boxes.size());
    std::iota(tree.order.begin(), tree.order.end(), 0U);
    Builder builder(boxes, leaf, mostDepth, &tree.order);
    // The top alone, then what is below it on all cores, each part by itself.
    constexpr std::uint32_t Part = 1U << 14;
    struct Pending {
        Builder::Range range;
        std::int32_t at = 0;
        std::vector<Node> nodes;
    };
    std::vector<Pending> pending;
    const bool isLarge = boxes.size() > 2 * Part;
    builder.node({0, static_cast<std::uint32_t>(boxes.size()), 1}, &tree.nodes, [&](const Builder::Range& range, std::int32_t at) {
        if (!isLarge || range.count > Part) {
            return false;
        }
        pending.push_back({range, at, {}});
        return true;
    });
    parallelFor(static_cast<int>(pending.size()), [&](int from, int to) {
        for (int i = from; i < to; ++i) {
            Pending& part = pending[static_cast<std::size_t>(i)];
            builder.node(part.range, &part.nodes, [](const Builder::Range&, std::int32_t) { return false; });
        }
    }, 1);
    for (Pending& part : pending) {
        // Its root is there already, the others go behind all.
        const auto moved = static_cast<std::int32_t>(tree.nodes.size()) - 1;
        for (Node& node : part.nodes) {
            node.child0 += node.child0 >= 0 ? moved : 0;
            node.child1 += node.child1 >= 0 ? moved : 0;
        }
        tree.nodes[static_cast<std::size_t>(part.at)] = part.nodes.front();
        tree.nodes.insert(tree.nodes.end(), part.nodes.begin() + 1, part.nodes.end());
    }
    return tree;
}

int RayTree::depth() const {
    const std::function<int(std::int32_t)> below = [&](std::int32_t at) -> int {
        if (at < 0) {
            return 0;
        }
        const Node& node = nodes[static_cast<std::size_t>(at)];
        return 1 + std::max(below(node.child0), below(node.child1));
    };
    return nodes.empty() ? 0 : below(0);
}

std::vector<RayTree::Box> triangleBoxes(const MeshData& mesh, std::uint32_t firstIndex, std::uint32_t indices) {
    std::vector<RayTree::Box> boxes(indices / 3);
    parallelFor(static_cast<int>(boxes.size()), [&](int from, int to) {
        for (int i = from; i < to; ++i) {
            RayTree::Box box = nothing();
            for (std::uint32_t c = 0; c < 3; ++c) {
                const float* p = &mesh.positions[static_cast<std::size_t>(mesh.indices[firstIndex + static_cast<std::uint32_t>(i) * 3 + c]) * 3];
                grow(&box, {{p[0], p[1], p[2]}, {p[0], p[1], p[2]}});
            }
            boxes[static_cast<std::size_t>(i)] = box;
        }
    }, 4096);
    return boxes;
}
