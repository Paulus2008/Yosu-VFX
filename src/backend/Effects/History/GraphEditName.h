#pragma once

#include <QString>

class EffectStack;

// What an edit did to a node graph, in words ("Connect", "Delete Node", "Move
// Node", ...): the name of its undo step.
QString graphEditName(const EffectStack& before, const EffectStack& after);
