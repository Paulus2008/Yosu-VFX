#pragma once

#include "backend/Effects/Stack/EffectStack.h"
#include "backend/Tracking/Analysis/PlanarAnalyzer.h"

// The result of the Planar Tracker as keys of its node: one per frame for the
// four corners, the nine values of the matrix and the confidence.
namespace PlanarKeyWriter {

// Replaces the keys of `tracker`; its reference frame becomes that of the run.
void write(EffectInstance* tracker, const PlanarRunResult& result);
// The keys go; the corners stay where they are at the reference frame.
void clear(EffectInstance* tracker);
bool hasKeys(const EffectInstance& tracker);
// A Corner Pin 2D whose To corners have the keys of `tracker`: it goes on
// without it.
EffectInstance cornerPin(const EffectInstance& tracker);

} // namespace PlanarKeyWriter
