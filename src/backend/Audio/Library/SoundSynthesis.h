#pragma once

#include "SoundCatalog.h"

#include <cstddef>
#include <vector>

// Calculates a sound of the catalogue (no music: MusicSynthesis), interleaved stereo:
// oscillators, noise and filters, no recording, the same every time. Peak at -1 dBFS, without
// a step at either end or, of a loop, between them. Used by tools/sound_library
// and the tests, not by the program.
constexpr int SynthesisRate = 48000;
std::vector<float> synthesiseSound(std::size_t indexInCatalog);
