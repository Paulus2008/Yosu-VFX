#pragma once

#include "backend/Effects/Catalog/EffectCatalog.h"
#include "backend/Simulation/ContainerBake.h"

#include <QString>

#include <cstdint>
#include <limits>
#include <optional>
#include <vector>

class EffectStack;
struct EffectInstance;

// VFX containers (VFX Subnet): a node with a graph of its own. What is wired into the
// container comes out of the Subnet Input inside, what is wired into the Subnet Output
// comes out of the container. Neither has fixed ports: a wire dropped on the free "+"
// slot makes one of its kind, named after what it was wired to, and a port nothing uses
// any more goes.
//
// A container has no passes of its own. EffectStack::flattened() replaces every wire
// that crosses its border by the wire it stands for, so the compiler sees one graph and a
// grouped graph renders exactly what it did before. A baked container is replaced by its
// pictures instead (ContainerBake::pictures).
namespace SubnetGraph {

inline const QString ContainerId = QStringLiteral("composite.subnet");
inline const QString InputId = QStringLiteral("composite.subnet.input");
inline const QString OutputId = QStringLiteral("composite.subnet.output");
// Stands for the baked pictures of an output in a flattened graph; in no catalog.
inline const QString BakedId = QStringLiteral("composite.subnet.baked");

// The ports of a boundary, counted from 0: slot 0 is EffectPorts::Main and kept for the
// first picture, the others lie from EffectPorts::Count on.
constexpr int MostSlots = 32;
constexpr int AddSlot = 1000; // the "+": makes a port
constexpr int portOf(int slot) noexcept { return slot == 0 ? EffectPorts::Main : EffectPorts::Count + slot - 1; }
constexpr int slotOf(int port) noexcept { return port == EffectPorts::Main ? 0 : port - EffectPorts::Count + 1; }
constexpr int AddPort = portOf(AddSlot);

struct Port {
    int slot = 0;
    EffectStream stream = EffectStream::Image;
    std::optional<SceneOp> accepts; // EffectPort::accepts
    QString name;
    bool operator==(const Port& o) const { return slot == o.slot && stream == o.stream && accepts == o.accepts && name == o.name; }
};

bool isContainer(const EffectInstance& node);
bool isBoundary(const EffectInstance& node); // Subnet Input or Output
bool isContainer(const EffectStack& stack, int endpoint);

// The ports of a boundary node, kept as its text; sorted by slot.
std::vector<Port> portsOf(const EffectInstance& boundary);
QString textOf(const std::vector<Port>& ports);
// Index of the Subnet Input or Output inside container `container`, or -1.
int boundaryOf(const EffectStack& stack, int container, const QString& id);
// The ports of the container itself.
std::vector<Port> inputsOf(const EffectStack& stack, int container);
std::vector<Port> outputsOf(const EffectStack& stack, int container);
// Adds one with a name of its own; its slot, or -1 if there is no room.
int declare(std::vector<Port>* ports, EffectStream stream, std::optional<SceneOp> accepts, const QString& name);

// What a new container starts with: a picture that goes straight through.
std::vector<EffectInstance> contentsOfNew(int container);

// --- bake ---------------------------------------------------------------------

namespace Values {
enum : int { AutoRebake };
}
// Pictures and samples are baked; scenes, curves, motions and cameras stay live, they
// cost next to nothing.
constexpr bool isBaked(EffectStream stream) noexcept {
    return stream == EffectStream::Image || stream == EffectStream::Mask || stream == EffectStream::Deep;
}
bool rebakes(const EffectInstance& container);
// Everything the pictures of `container` depend on, like SimulationGraph::identityOf().
// `flat`: the graph without containers (EffectStack::flattened() without bakes).
std::uint64_t identityOf(const EffectStack& stack, const EffectStack& flat, int container, const EffectContext& context);
// The bake it shows: that of `identity`, or the one it is frozen with.
ContainerBake bakeOf(const EffectInstance& container, std::uint64_t identity, const ContainerBakes& store);

} // namespace SubnetGraph
