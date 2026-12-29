#pragma once

#include "backend/Effects/Catalog/EffectCatalog.h"
#include "backend/Simulation/SimulationParameters.h"

#include <cstdint>
#include <optional>
#include <vector>

class EffectStack;
struct EffectInstance;

// The graph inside a Simulation Subnet: which nodes belong to it, what it puts out and
// what a bake of it is called. Compiling it is the task of the graph compiler
// (EffectStack.cpp).
namespace SimulationGraph {

// The operation of a node; none for all others.
std::optional<SimulationOp> opOf(const EffectStack& stack, int endpoint);
// The Sim Output inside `container` (a node id), or -1.
int outputNodeOf(const EffectStack& stack, int container);

struct Output {
    SimulationOutput output;
    QString label;
    EffectStream stream;
};
const Output& outputInfo(SimulationOutput output);
// What the container puts out now, by the wires and switches of its Sim Output.
std::vector<Output> outputsOf(const EffectStack& stack, int container);
// Whether something is wired into `port` (EffectPorts) of its Sim Output.
bool isWired(const EffectStack& stack, int container, int port);

// Everything the final simulation of `container` depends on: the nodes that reach its
// Sim Output with their values, keys, links and shapes, what they are wired to
// outside, the clip and its speed, the frame rate and size of the timeline, and the
// state of every file among them (size and time of change, Files/FileStamps.h).
// Looks, names, places and node ids do not count, nor does the size of the picture
// (that of the viewer changes with its load). The same in every run, so it names the
// bake (SimulationStore).
std::uint64_t identityOf(const EffectStack& stack, int container, const EffectContext& context);
// The same of pictures (the bake of a VFX container): what `sources` put out, pairs of a
// number and an endpoint. Looks count, and what EffectContext::pictures says.
std::uint64_t identityOfPictures(const EffectStack& stack, const std::vector<int>& sources, const EffectContext& context);

// A frozen cache shows the bake it was frozen with, whatever changes since; none: it
// is not. Kept as the text of the container.
std::optional<std::uint64_t> frozenBakeOf(const EffectInstance& container);
QString frozenText(std::uint64_t bake);
bool rebakes(const EffectInstance& container); // Auto-Rebake on Change, and not frozen

// The nodes a new container starts with: Sim Input, Sim Output and an emitter.
std::vector<EffectInstance> contentsOfNew(int container);

} // namespace SimulationGraph
