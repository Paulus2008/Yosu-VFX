#pragma once

#include "Instruments.h"

#include <utility>

// A piece of the bundled music on its four stems, and who writes it.
namespace Synthesis {

struct Track {
    Track(double seconds, int tempo)
        : beat(60.0 / tempo), bar(4.0 * beat), length(seconds), drums(frames()), bass(frames()), synths(frames()), strings(frames()) {}
    std::size_t frames() const { return static_cast<std::size_t>(std::llround(length * Rate)); }
    // The stems at these levels beside each other (RMS, dB).
    void balance(double d, double b, double s, double v) {
        const std::array<std::pair<Ring*, double>, 4> stems{{{&drums, d}, {&bass, b}, {&synths, s}, {&strings, v}}};
        for (const auto& [stem, decibel] : stems) {
            const double gain = level(decibel) / std::max(stem->power(), 1e-9);
            stem->scale([gain](double) { return gain; });
        }
    }
    // The same course for all of them, by the bar.
    void shape(const std::function<double(double)>& gainAtBar) {
        for (Ring* stem : {&drums, &bass, &synths, &strings}) {
            stem->scale([&](double x) { return gainAtBar(x * length / bar); });
        }
    }

    double beat;
    double bar;
    double length;
    Ring drums;
    Ring bass;
    Ring synths;
    Ring strings;
};

using Chord = std::array<double, 4>; // root in the bass, then three voices

struct Score {
    const char* stem; // music/<stem>/<stem>_mix
    void (*write)(Track& track);
};
const std::vector<Score>& loopScores();  // eight bars each
const std::vector<Score>& sceneScores(); // whole pieces with a beginning and an end

} // namespace Synthesis
