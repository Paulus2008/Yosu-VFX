#pragma once

#include "EffectStack.h"

#include <QString>

#include <functional>
#include <optional>
#include <vector>

// Premultiplication tracking: the alpha state of every picture in the graph,
// from the graph alone (no pixels, no cost per frame). A picture enters as
// its Alpha Mode says (Media In, Media node), on Auto as its file says;
// every node works on straight alpha and
// only the Premultiply / Unpremultiply nodes change the state
// (EffectDefinition::alphaRole). All other nodes hand on what they get.
enum class AlphaMode { Straight, Premultiplied };

// What the file of a footage says about its alpha (`media`: Media Bin path,
// empty = the clip), none = nothing: then straight, as every importer
// delivers it. Known to the host from the import.
using FootageAlpha = std::function<std::optional<AlphaMode>(const QString& media)>;

// The state at the output of `endpoint` (node id, Media In; Media Out: what
// arrives there). Bypassed nodes hand on their main input.
AlphaMode alphaModeAt(const EffectStack& stack, int endpoint, const FootageAlpha& footage = {});

// A place where the state is wrong; `node` is the endpoint that receives it.
struct AlphaWarning {
    int node = EffectStack::Unconnected;
    QString text;
};
// The warnings of the rendered graph, in storage order, Media Out last.
// Where a wrong state passes several nodes, only the first one is named.
std::vector<AlphaWarning> alphaWarnings(const EffectStack& stack, const FootageAlpha& footage = {});
