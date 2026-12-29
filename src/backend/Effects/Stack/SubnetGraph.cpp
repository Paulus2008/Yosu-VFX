#include "SubnetGraph.h"

#include "EffectStack.h"
#include "SimulationGraph.h"

#include <QCoreApplication>
#include <QStringList>

#include <algorithm>
#include <cmath>

namespace {

constexpr QLatin1Char Field(';');
constexpr QLatin1Char Line('\n');
constexpr int LastStream = static_cast<int>(EffectStream::Field);

const EffectInstance* nodeOf(const EffectStack& stack, int endpoint) {
    const int index = stack.indexOfNode(endpoint);
    return index < 0 ? nullptr : &stack.instances()[static_cast<std::size_t>(index)];
}

} // namespace

bool SubnetGraph::isContainer(const EffectInstance& node) { return node.effectId == ContainerId; }
bool SubnetGraph::isBoundary(const EffectInstance& node) { return node.effectId == InputId || node.effectId == OutputId; }
bool SubnetGraph::isContainer(const EffectStack& stack, int endpoint) {
    const EffectInstance* node = nodeOf(stack, endpoint);
    return node && isContainer(*node);
}

// A line a port: slot;stream;accepted 3D node or -1;name.
std::vector<SubnetGraph::Port> SubnetGraph::portsOf(const EffectInstance& boundary) {
    std::vector<Port> ports;
    const QStringList lines = boundary.text.split(Line, Qt::SkipEmptyParts);
    for (const QString& line : lines) {
        bool isSlot = false;
        bool isStream = false;
        Port port;
        port.slot = line.section(Field, 0, 0).toInt(&isSlot);
        const int stream = line.section(Field, 1, 1).toInt(&isStream);
        const int accepts = line.section(Field, 2, 2).toInt();
        const bool taken = std::any_of(ports.begin(), ports.end(), [&port](const Port& other) { return other.slot == port.slot; });
        if (!isSlot || !isStream || taken || port.slot < 0 || port.slot >= MostSlots || stream < 0 || stream > LastStream) {
            continue; // of a newer version, or damaged
        }
        port.stream = static_cast<EffectStream>(stream);
        port.accepts = accepts < 0 ? std::nullopt : std::optional(static_cast<SceneOp>(accepts));
        port.name = line.section(Field, 3);
        ports.push_back(std::move(port));
    }
    std::sort(ports.begin(), ports.end(), [](const Port& a, const Port& b) { return a.slot < b.slot; });
    return ports;
}

QString SubnetGraph::textOf(const std::vector<Port>& ports) {
    QStringList lines;
    for (const Port& port : ports) {
        QString name = port.name;
        lines.append(QStringLiteral("%1;%2;%3;").arg(port.slot).arg(static_cast<int>(port.stream)).arg(port.accepts ? static_cast<int>(*port.accepts) : -1) +
                     name.replace(Line, QLatin1Char(' ')));
    }
    return lines.join(Line);
}

int SubnetGraph::boundaryOf(const EffectStack& stack, int container, const QString& id) {
    const int inside = EffectStack::nodeOfEndpoint(container);
    const std::vector<EffectInstance>& nodes = stack.instances();
    const auto found = std::find_if(nodes.begin(), nodes.end(), [&](const EffectInstance& node) { return node.container == inside && node.effectId == id; });
    return inside == 0 || found == nodes.end() ? -1 : static_cast<int>(found - nodes.begin());
}

std::vector<SubnetGraph::Port> SubnetGraph::inputsOf(const EffectStack& stack, int container) {
    const int index = boundaryOf(stack, container, InputId);
    return index < 0 ? std::vector<Port>() : portsOf(stack.instances()[static_cast<std::size_t>(index)]);
}
std::vector<SubnetGraph::Port> SubnetGraph::outputsOf(const EffectStack& stack, int container) {
    const int index = boundaryOf(stack, container, OutputId);
    return index < 0 ? std::vector<Port>() : portsOf(stack.instances()[static_cast<std::size_t>(index)]);
}

int SubnetGraph::declare(std::vector<Port>* ports, EffectStream stream, std::optional<SceneOp> accepts, const QString& name) {
    const auto isTaken = [ports](int slot) { return std::any_of(ports->begin(), ports->end(), [slot](const Port& p) { return p.slot == slot; }); };
    int slot = isDataStream(stream) || stream == EffectStream::Deep ? 1 : 0;
    while (slot < MostSlots && isTaken(slot)) {
        ++slot;
    }
    if (slot == MostSlots) {
        return -1;
    }
    const auto isUsed = [ports](const QString& text) { return std::any_of(ports->begin(), ports->end(), [&text](const Port& p) { return p.name == text; }); };
    QString own = name;
    for (int number = 2; isUsed(own); ++number) {
        own = QStringLiteral("%1 %2").arg(name).arg(number);
    }
    ports->push_back({slot, stream, accepts, own});
    std::sort(ports->begin(), ports->end(), [](const Port& a, const Port& b) { return a.slot < b.slot; });
    return slot;
}

std::vector<EffectInstance> SubnetGraph::contentsOfNew(int container) {
    std::vector<EffectInstance> nodes{EffectStack::instanceOf(InputId), EffectStack::instanceOf(OutputId)};
    for (EffectInstance& node : nodes) {
        node.container = container;
        std::vector<Port> ports;
        declare(&ports, EffectStream::Image, std::nullopt, QCoreApplication::translate("Effects", "Image"));
        node.text = textOf(ports);
    }
    return nodes;
}

bool SubnetGraph::rebakes(const EffectInstance& container) {
    const std::vector<float> values = container.valuesAt(0);
    return values.size() > Values::AutoRebake && values[Values::AutoRebake] > 0.5F && !SimulationGraph::frozenBakeOf(container);
}

std::uint64_t SubnetGraph::identityOf(const EffectStack& stack, const EffectStack& flat, int container, const EffectContext& context) {
    std::vector<int> sources;
    for (const Port& port : outputsOf(stack, container)) {
        if (isBaked(port.stream)) {
            sources.push_back(port.slot);
            sources.push_back(flat.sourceOf(stack.instances()[static_cast<std::size_t>(boundaryOf(stack, container, OutputId))].nodeId, portOf(port.slot)));
        }
    }
    return SimulationGraph::identityOfPictures(flat, sources, context);
}

ContainerBake SubnetGraph::bakeOf(const EffectInstance& container, std::uint64_t identity, const ContainerBakes& store) {
    const ContainerBake bake = store.find(SimulationGraph::frozenBakeOf(container).value_or(identity));
    return bake.pictures.empty() ? ContainerBake() : bake;
}
