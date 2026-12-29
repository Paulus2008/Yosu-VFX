#include "TitleSection.h"

#include "backend/Effects/Catalog/TextValues.h"

#include <algorithm>
#include <vector>

namespace {

constexpr int Nothing = EffectStack::Unconnected;

// What endpoint `end` depends on when nothing comes through node `without`. One flag
// per row of the graph; the last one is Media In.
std::vector<char> reached(const EffectStack& graph, int without, int end) {
    const std::vector<EffectInstance>& nodes = graph.instances();
    std::vector<char> seen(nodes.size() + 1, 0);
    std::vector<int> open{EffectStack::nodeOfEndpoint(end)};
    while (!open.empty()) {
        const int id = open.back();
        open.pop_back();
        if (id == Nothing || id == without) {
            continue;
        }
        if (id == EffectStack::MediaIn) {
            seen.back() = 1;
            continue;
        }
        const int row = graph.indexOfNode(id);
        if (row < 0 || seen[static_cast<std::size_t>(row)]) {
            continue;
        }
        seen[static_cast<std::size_t>(row)] = 1;
        const EffectInstance& node = nodes[static_cast<std::size_t>(row)];
        for (int port = 0; port < node.portCount(); ++port) {
            open.push_back(EffectStack::nodeOfEndpoint(node.inputAt(port)));
        }
        for (const ParameterLink& link : node.links.all()) {
            open.push_back(link.node > 0 ? link.node : Nothing);
        }
        for (const int inside : graph.nodesIn(node.nodeId)) { // what lies in a container lies where that does
            open.push_back(nodes[static_cast<std::size_t>(inside)].nodeId);
        }
    }
    return seen;
}

// A place every way leads through, and what lies behind it.
struct Gate {
    int node = EffectStack::MediaIn;
    std::vector<char> after;
    std::ptrdiff_t count = 0;
};

// From Media Out to Media In.
std::vector<Gate> gatesOf(const EffectStack& graph) {
    const int out = graph.sourceOf(EffectStack::MediaOut);
    const std::vector<char> all = reached(graph, Nothing, out);
    std::vector<Gate> gates;
    const auto add = [&](int node) {
        Gate gate{node, reached(graph, node, out), 0};
        if (gate.after.back() == 0) {
            gate.count = std::count(gate.after.begin(), gate.after.end(), 1);
            gates.push_back(std::move(gate));
        }
    };
    for (std::size_t row = 0; all.back() != 0 && row + 1 < all.size(); ++row) {
        if (all[row]) {
            add(graph.instances()[row].nodeId);
        }
    }
    add(EffectStack::MediaIn);
    std::sort(gates.begin(), gates.end(), [](const Gate& a, const Gate& b) { return a.count < b.count; });
    return gates;
}

// The picture a template that fills the frame was put over: the end of what still hangs on
// Media In and leads nowhere. Media In if there is none, or more than one.
int covered(const EffectStack& graph) {
    std::vector<int> ends;
    for (const EffectInstance& node : graph.instances()) {
        const auto feeds = [&node](const EffectInstance& other) {
            for (int port = 0; port < other.portCount(); ++port) {
                if (EffectStack::nodeOfEndpoint(other.inputAt(port)) == node.nodeId) {
                    return true;
                }
            }
            return false;
        };
        if (node.container == 0 && reached(graph, Nothing, node.nodeId).back() != 0 && std::none_of(graph.instances().begin(), graph.instances().end(), feeds)) {
            ends.push_back(node.nodeId);
        }
    }
    return ends.size() == 1 ? ends.front() : EffectStack::MediaIn;
}

} // namespace

EffectStack TitleSection::removedFrom(const EffectStack& graph) {
    const std::vector<EffectInstance>& nodes = graph.instances();
    const int output = EffectStack::nodeOfEndpoint(graph.sourceOf(EffectStack::MediaOut));
    const std::vector<Gate> gates = gatesOf(graph);
    // Between gate `from` and gate `to`; from -1: Media Out.
    const auto lies = [&gates](std::size_t row, std::ptrdiff_t from, std::size_t to) {
        return gates[to].after[row] && (from < 0 || !gates[static_cast<std::size_t>(from)].after[row]);
    };
    std::ptrdiff_t from = -1;
    std::size_t to = 0;
    int part = -1; // of the title; 0: it has none
    for (; to < gates.size() && part < 0; ++to) {
        from = static_cast<std::ptrdiff_t>(to) - 1;
        for (std::size_t row = 0; row < nodes.size(); ++row) {
            if (lies(row, from, to) && TextValues::isTitle(nodes[row].effectId)) {
                part = std::max(part, nodes[row].part);
            }
        }
    }
    if (part < 0) {
        return graph;
    }
    --to;
    for (std::size_t row = 0; part > 0 && row < nodes.size(); ++row) {
        if (nodes[row].part != part || !gates.back().after[row]) {
            continue;
        }
        while (from >= 0 && gates[static_cast<std::size_t>(from)].after[row]) {
            --from;
        }
        while (!gates[to].after[row]) {
            ++to;
        }
    }

    const int first = from < 0 ? output : gates[static_cast<std::size_t>(from)].node;
    const bool fills = reached(graph, Nothing, graph.sourceOf(EffectStack::MediaOut)).back() == 0;
    const int below = fills ? covered(graph) : gates[to].node;
    EffectStack result = graph;
    for (std::size_t row = 0; from >= 0 && row < nodes.size(); ++row) {
        for (int port = 0; gates[static_cast<std::size_t>(from)].after[row] && port < nodes[row].portCount(); ++port) {
            if (EffectStack::nodeOfEndpoint(nodes[row].inputAt(port)) == first) {
                result.connect(below, nodes[row].nodeId, port);
            }
        }
    }
    if (first == output) {
        result.connect(below, EffectStack::MediaOut);
    }
    for (std::size_t row = 0; row < nodes.size(); ++row) {
        if (lies(row, from, to) || (part > 0 && nodes[row].part == part)) {
            result.remove(result.indexOfNode(nodes[row].nodeId)); // one inside another may be gone: no index
        }
    }
    return result;
}
