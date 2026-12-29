#pragma once

#include "SoundCatalog.h"

#include <array>
#include <cstddef>
#include <vector>

// Calculates a track of music as a loop without a seam: every note is written round the
// end into the beginning, and echo and reverb have run through once before. Interleaved
// stereo by MusicPart: the mix, peak at -1 dBFS, and the stems that add up to it.
// `mixInCatalog` is the index of the mix. Used by tools/sound_library and the tests, not
// by the program.
std::array<std::vector<float>, MusicParts> synthesiseTrack(std::size_t mixInCatalog);
