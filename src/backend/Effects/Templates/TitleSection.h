#pragma once

#include "backend/Effects/Stack/EffectStack.h"

// The part of a graph that writes a title. It lies between two places every way from
// Media In to Media Out leads through: the ones nearest to Media Out with a text in
// between, wide enough for every node of its template (EffectInstance::part).
namespace TitleSection {

// The graph without it: what followed the title gets the picture that went into
// it. `graph` itself if nothing is written there.
EffectStack removedFrom(const EffectStack& graph);

} // namespace TitleSection
