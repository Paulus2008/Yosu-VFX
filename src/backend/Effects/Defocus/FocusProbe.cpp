#include "FocusProbe.h"

#include "DefocusParameters.h"
#include "backend/Effects/Channels/ChannelRouting.h"
#include "backend/Effects/Channels/LayerTap.h"

#include <algorithm>
#include <cmath>

std::optional<FocusProbe> FocusProbe::of(const EffectStack& stack, int nodeId, std::int64_t frame) {
    const int index = stack.indexOfNode(nodeId);
    const EffectInstance* node = index < 0 ? nullptr : &stack.instances()[static_cast<std::size_t>(index)];
    if (!node || node->effectId != DefocusValues::Id) {
        return std::nullopt;
    }
    const int feed = node->second != EffectStack::Unconnected ? node->second : node->input;
    const auto pick = ChannelRouting::Copy::Pick::parse(node->text);
    std::optional<EffectStack> graph = layerTap(stack, feed, pick.layer);
    if (!graph) {
        return std::nullopt;
    }
    FocusProbe probe{std::move(*graph), pick.channel, DefocusProgram::Depth::Distance, 0.1F, 100.0F};
    const std::vector<float> values = EffectCatalog::instance().find(node->effectId)->normalizedValues(node->valuesAt(frame));
    probe.depth = static_cast<DefocusProgram::Depth>(static_cast<int>(values[DefocusValues::Convention] + 0.5F));
    probe.nearest = values[DefocusValues::Near];
    probe.farthest = values[DefocusValues::Far];
    return probe;
}

std::optional<float> FocusProbe::distanceAt(const QImage& picture, const QPointF& at) const {
    const int x = static_cast<int>(std::floor(at.x() * picture.width()));
    const int y = static_cast<int>(std::floor(at.y() * picture.height()));
    if (picture.format() != QImage::Format_RGBA32FPx4 || !picture.valid(x, y)) {
        return std::nullopt;
    }
    const float value = reinterpret_cast<const float*>(picture.constScanLine(y))[x * 4 + std::clamp(channel, 0, 3)];
    const float distance = DefocusProgram::distanceOf(value, depth, nearest, farthest);
    return std::isfinite(distance) && distance > 0.0F ? std::make_optional(distance) : std::nullopt;
}
