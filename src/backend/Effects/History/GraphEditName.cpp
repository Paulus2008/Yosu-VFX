#include "GraphEditName.h"

#include "backend/Effects/Stack/EffectStack.h"

#include <QCoreApplication>

#include <algorithm>

namespace {

QString text(const char* source) {
    return QCoreApplication::translate("GraphEditName", source);
}

} // namespace

QString graphEditName(const EffectStack& before, const EffectStack& after) {
    if (after.size() > before.size()) {
        return text("Add Node");
    }
    if (after.size() < before.size()) {
        return text("Delete Node");
    }
    // Wires first: snapping a node into a wire also moves it.
    int added = 0;
    int removed = 0;
    const auto compare = [&](int from, int to) {
        if (from != to) {
            added += to != EffectStack::Unconnected ? 1 : 0;
            removed += from != EffectStack::Unconnected ? 1 : 0;
        }
    };
    compare(before.sourceOf(EffectStack::MediaOut), after.sourceOf(EffectStack::MediaOut));
    bool moved = !(before.mediaInPosition() == after.mediaInPosition()) ||
                 !(before.mediaOutPosition() == after.mediaOutPosition());
    bool toggled = false;
    bool keys = false;
    bool links = false;
    bool shapes = false;
    for (const EffectInstance& node : after.instances()) {
        const int index = before.indexOfNode(node.nodeId);
        if (index < 0) {
            return text("Replace Node");
        }
        const EffectInstance& old = before.instances()[static_cast<std::size_t>(index)];
        for (int port = 0; port < std::max(old.portCount(), node.portCount()); ++port) {
            compare(old.inputAt(port), node.inputAt(port));
        }
        moved = moved || old.x != node.x || old.y != node.y;
        toggled = toggled || old.enabled != node.enabled;
        keys = keys || old.animation != node.animation;
        links = links || !(old.links == node.links);
        shapes = shapes || !(old.roto == node.roto || (old.roto && node.roto && *old.roto == *node.roto));
    }
    if (added > 0) {
        return removed > 0 || added > 1 ? text("Reconnect") : text("Connect");
    }
    if (removed > 0) {
        return text("Disconnect");
    }
    return toggled ? text("Bypass Node")
           : links ? text("Edit Expression")
           : shapes ? text("Edit Roto")
           : keys   ? text("Edit Keyframes")
           : moved  ? text("Move Node")
                    : text("Edit Parameter");
}
