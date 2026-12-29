#pragma once

#include <vector>

// Both ears for one direction.
struct EarPair {
    std::vector<float> left;
    std::vector<float> right;
};

// The responses of a calculated head: a rigid sphere with ears, after C. P.
// Brown and R. O. Duda, "A structural model for binaural sound synthesis"
// (1998): the way round the head (delay), its shadow (a filter of first
// order) and the echoes of the outer ear, which tell the height.
// Degrees; the azimuth clockwise from the front.
EarPair calculatedHead(float azimuth, float elevation, int sampleRate);
