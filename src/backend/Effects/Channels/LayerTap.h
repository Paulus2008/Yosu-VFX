#pragma once

#include "backend/Effects/Stack/EffectStack.h"

#include <optional>

// `stack` with one layer of what `endpoint` hands on as its picture, the
// numbers untouched (Media Out reads a Shuffle that takes that layer). Nothing
// if nothing is wired there. For looking at a layer (focus picker) and for
// writing it (EXR export).
std::optional<EffectStack> layerTap(const EffectStack& stack, int endpoint, const QString& layer);
