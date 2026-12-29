#include "TrackSource.h"

#include "backend/Effects/Catalog/EffectCatalog.h"
#include "backend/ImageIO/MediaAddress.h"

#include <QCoreApplication>

#include <cmath>

namespace {

QString text(const char* source) {
    return QCoreApplication::translate("TrackSource", source);
}

const EffectInstance* nodeAt(const EffectStack& stack, int endpoint) {
    const int index = stack.indexOfNode(endpoint);
    return index < 0 ? nullptr : &stack.instances()[static_cast<std::size_t>(index)];
}

} // namespace

QString TrackSource::describe() const {
    QString line;
    switch (kind) {
    case Kind::None:
        return text("none: %1").arg(reason);
    case Kind::Clip:
        line = wired ? text("Media In (the clip)") : text("Media In (the clip; Source not wired)");
        break;
    case Kind::Media:
        line = text("Media: %1").arg(MediaAddress::displayName(media));
        if (frameOffset != 0) {
            line += text(", offset %1 frames").arg(frameOffset);
        }
        break;
    }
    if (throughEffects) {
        line += text(" (the footage; effects before the tracker are not analyzed)");
    }
    return line;
}

TrackSource trackSource(const EffectStack& stack, int trackerNodeId, std::int64_t frame) {
    if (stack.hasContainers()) {
        return trackSource(stack.flattened(), trackerNodeId, frame);
    }
    TrackSource source;
    const EffectInstance* tracker = nodeAt(stack, trackerNodeId);
    if (!tracker) {
        source.reason = text("not a node of this graph");
        return source;
    }
    int endpoint = tracker->input;
    source.wired = endpoint != EffectStack::Unconnected;
    if (!source.wired) {
        endpoint = EffectStack::MediaIn;
    }
    // Upstream along main inputs; a graph has at most size() nodes, so a
    // longer walk is a cycle.
    for (int steps = 0; steps <= stack.size(); ++steps) {
        if (endpoint == EffectStack::MediaIn) {
            source.kind = TrackSource::Kind::Clip;
            source.footage = EffectStack::MediaIn;
            return source;
        }
        const EffectInstance* node = nodeAt(stack, endpoint);
        const EffectDefinition* definition = node ? EffectCatalog::instance().find(node->effectId) : nullptr;
        if (!definition) {
            source.reason = text("the Source input leads to no node");
            return source;
        }
        if (definition->usesMedia()) {
            source.kind = TrackSource::Kind::Media;
            source.footage = endpoint;
            source.media = node->media;
            const std::vector<float> values = definition->normalizedValues(node->valuesAt(frame));
            source.frameOffset = values.size() > 1 ? std::llround(values[1]) : 0; // "offset"
            source.fit = values.empty() ? 0 : static_cast<int>(values[0]);
            if (source.media.isEmpty()) {
                source.kind = TrackSource::Kind::None;
                source.reason = text("the Media node has no media");
            }
            return source;
        }
        const std::optional<EffectPort> main = definition->port(EffectPorts::Main);
        if (!main || main->stream == EffectStream::Scene || isDataStream(main->stream) ||
            node->input == EffectStack::Unconnected) {
            source.reason = text("%1 makes its picture itself (no footage to track); wire Media In or a Media "
                                 "node into Source")
                                .arg(definition->name());
            return source;
        }
        source.throughEffects = true;
        endpoint = node->input;
    }
    source.reason = text("the Source input runs in a cycle");
    return source;
}
