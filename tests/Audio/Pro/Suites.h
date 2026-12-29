#pragma once

#include <atomic>

// The parts of audio_dsp_pro_tests.
namespace protests {

extern std::atomic<long long> allocations; // of the whole program

void testProcessing(); // equalizer, dynamics, sub-harmonics, reverb: numbers and cost
void testMix();        // strips in the mix, direct routing, room, ADM bed, normalisation
void testLive();       // rings, lanes, spectrum, recording, sound library
void testPages();      // speaker boxes, panels, dialogs in the window

} // namespace protests
