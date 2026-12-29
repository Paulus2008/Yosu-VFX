#include "LayerTap.h"

#include "ChannelRouting.h"

std::optional<EffectStack> layerTap(const EffectStack& stack, int endpoint, const QString& layer) {
    if (endpoint == EffectStack::Unconnected) {
        return std::nullopt;
    }
    ChannelRouting::Shuffle routing;
    routing.in[0] = layer;
    EffectInstance shuffle = EffectStack::instanceOf(QStringLiteral("composite.shuffle"));
    shuffle.text = routing.toString();
    EffectStack tapped = stack;
    const int source = stack.indexOfNode(endpoint);
    shuffle.container = source < 0 ? 0 : stack.instances()[static_cast<std::size_t>(source)].container;
    const int added = tapped.addUnconnected(std::move(shuffle));
    if (added < 0) {
        return std::nullopt;
    }
    const int id = tapped.instances()[static_cast<std::size_t>(added)].nodeId;
    if (!tapped.connect(endpoint, id) || !tapped.connect(id, EffectStack::MediaOut)) {
        return std::nullopt;
    }
    return tapped;
}
