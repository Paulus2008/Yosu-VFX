#pragma once

#include "backend/Effects/Stack/EffectStack.h"

#include <QJsonArray>
#include <QJsonObject>

// The node graph of a clip as scripts see it. Only data.
namespace GraphScript {

// Every node there is: id, name, category, ports, parameters.
QJsonArray catalog();

// The nodes with their inputs and the values their parameters have at rest.
QJsonObject describe(const EffectStack& graph);

// {"do": "add" | "remove" | "connect" | "disconnect" | "enable" | "set", ...}, as
// TimelineScript::edit(). `origin`: the frame of its source a clip begins with;
// scripts count the frames of keys from there.
QJsonArray edit(EffectStack& graph, const QJsonArray& edits, std::int64_t origin);

} // namespace GraphScript
