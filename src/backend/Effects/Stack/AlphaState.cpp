#include "AlphaState.h"

#include <QCoreApplication>

#include <unordered_map>

namespace {

QString text(const char* message) { return QCoreApplication::translate("Effects", message); }

// One walk over the graph; every node is visited once.
class AlphaWalk final {
public:
    AlphaWalk(const EffectStack& stack, const FootageAlpha& footage) : stack_(stack), footage_(footage) {}

    // The state of a source as set or as its file says; none if `endpoint`
    // is no source or nobody knows.
    std::optional<AlphaMode> stated(int endpoint) const {
        const EffectInstance* node = instance(endpoint);
        AlphaSetting setting = stack_.mediaInAlpha();
        if (node) {
            const EffectDefinition* definition = EffectCatalog::instance().find(node->effectId);
            if (!definition || !definition->usesMedia()) {
                return std::nullopt;
            }
            const std::vector<float> values = definition->normalizedValues(node->values);
            setting = values.size() > 2 ? alphaSettingOf(static_cast<int>(values[2])) : AlphaSetting::Auto; // "alpha"
        } else if (endpoint != EffectStack::MediaIn) {
            return std::nullopt;
        }
        switch (setting) {
        case AlphaSetting::Premultiplied: return AlphaMode::Premultiplied;
        case AlphaSetting::Straight: return AlphaMode::Straight;
        case AlphaSetting::Auto: break;
        }
        return footage_ ? footage_(node ? node->media : QString()) : std::nullopt;
    }

    AlphaMode at(int endpoint) {
        if (endpoint == EffectStack::MediaOut) {
            return at(stack_.sourceOf(EffectStack::MediaOut, EffectPorts::Main));
        }
        const EffectInstance* node = instance(endpoint);
        if (!node) {
            return stated(endpoint).value_or(AlphaMode::Straight);
        }
        // Entered before its inputs: ends a loop in a damaged file.
        const auto [entry, added] = modes_.try_emplace(endpoint, AlphaMode::Straight);
        if (!added) {
            return entry->second;
        }
        const EffectDefinition* definition = EffectCatalog::instance().find(node->effectId);
        AlphaMode mode = AlphaMode::Straight;
        if (definition && node->enabled && definition->alphaRole() != AlphaRole::Straight) {
            mode = definition->alphaRole() == AlphaRole::ToPremultiplied ? AlphaMode::Premultiplied
                                                                        : AlphaMode::Straight;
        } else if (definition && (!node->enabled || definition->outputStream() == EffectStream::Image)) {
            const std::optional<EffectPort> main = definition->port(EffectPorts::Main);
            if (main && !isDataStream(main->stream)) {
                mode = at(node->input);
            } else {
                mode = stated(endpoint).value_or(AlphaMode::Straight);
            }
        }
        modes_[endpoint] = mode;
        return mode;
    }

    const EffectInstance* instance(int endpoint) const {
        const int index = stack_.indexOfNode(endpoint);
        return index < 0 ? nullptr : &stack_.instances()[static_cast<std::size_t>(index)];
    }

    // True if a node upstream on the main path already received it wrong.
    bool reported(int endpoint) const {
        for (int guard = stack_.size(); guard > 0; --guard) {
            const EffectInstance* node = instance(endpoint);
            const EffectDefinition* definition =
                node ? EffectCatalog::instance().find(node->effectId) : nullptr;
            if (!definition || !definition->hasPort(EffectPorts::Main)) {
                return false;
            }
            if (node->enabled) {
                return definition->alphaRole() == AlphaRole::Straight;
            }
            endpoint = node->input;
        }
        return false;
    }

private:
    const EffectStack& stack_;
    const FootageAlpha& footage_;
    std::unordered_map<int, AlphaMode> modes_;
};

} // namespace

AlphaMode alphaModeAt(const EffectStack& stack, int endpoint, const FootageAlpha& footage) {
    return stack.hasContainers() ? AlphaWalk(stack.flattened(), footage).at(endpoint) : AlphaWalk(stack, footage).at(endpoint);
}

std::vector<AlphaWarning> alphaWarnings(const EffectStack& stack, const FootageAlpha& footage) {
    if (stack.hasContainers()) {
        return alphaWarnings(stack.flattened(), footage);
    }
    std::vector<AlphaWarning> warnings;
    AlphaWalk walk(stack, footage);
    for (const int index : stack.renderedNodes()) {
        const EffectInstance& node = stack.instances()[static_cast<std::size_t>(index)];
        const EffectDefinition* definition = EffectCatalog::instance().find(node.effectId);
        if (!definition || !node.enabled) {
            continue;
        }
        const AlphaRole role = definition->alphaRole();
        if (role == AlphaRole::ToStraight) {
            // Directly after a source of which nothing is known it states that
            // the footage was delivered premultiplied.
            const EffectInstance* source = walk.instance(node.input);
            const bool unknown = (!source || source->effectId == QLatin1String("composite.media")) &&
                                 !walk.stated(node.input);
            if (!unknown && walk.at(node.input) == AlphaMode::Straight) {
                warnings.push_back({node.nodeId, text("%1 gets a picture that is already straight: its edges "
                                                      "become too bright.").arg(definition->name())});
            }
            continue;
        }
        for (const EffectPort& port : stack.portsOf(node.nodeId)) {
            const int source = node.inputAt(port.index);
            if (port.stream != EffectStream::Image || source == EffectStack::Unconnected ||
                walk.at(source) != AlphaMode::Premultiplied || walk.reported(source)) {
                continue;
            }
            warnings.push_back(
                {node.nodeId, role == AlphaRole::ToPremultiplied
                                  ? text("%1 gets a picture that is already premultiplied: its edges become "
                                         "too dark.").arg(definition->name())
                                  : text("%1 (%2) gets premultiplied alpha but works on straight alpha: put an "
                                         "Unpremultiply before it.").arg(definition->name(), port.label)});
            break;
        }
    }
    if (stack.isConnected() && walk.at(stack.sourceOf(EffectStack::MediaOut, EffectPorts::Main)) == AlphaMode::Premultiplied &&
        !walk.reported(stack.sourceOf(EffectStack::MediaOut, EffectPorts::Main))) {
        warnings.push_back({EffectStack::MediaOut,
                            text("Media Out gets premultiplied alpha: the viewer and the export multiply it again "
                                 "(dark edges). Put an Unpremultiply before it.")});
    }
    return warnings;
}
