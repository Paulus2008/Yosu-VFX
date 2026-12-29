#pragma once

#include "backend/Audio/Spatial/SpeakerLayout.h"

#include <array>

// The LFE filter of the bus. The LFE channel gets a Linkwitz-Riley low-pass
// of 4th order (two Butterworth biquads, 24 dB per octave, -6 dB at the
// cutoff), every other channel the all-pass of 2nd order whose phase is that
// of the low-pass at every frequency. So LFE and mains stay in phase and add
// up without cancelling, and no latency is needed.
//
// Linear, so filtered stems still add up to the filtered mix. No allocation.
class LfeCrossover final {
public:
    // 0 Hz: passes the samples unchanged. Keeps the state when nothing changes.
    void configure(float cutoffHz, int sampleRate) noexcept;
    void reset() noexcept;
    // In place. `lfeChannel` of the bus is the LFE; -1: a bus without one
    // (an object), which gets the all-pass only.
    void process(const AudioBusView& bus, int lfeChannel, int frames) noexcept;

private:
    using State = std::array<double, 2>;
    void lowPass(float* samples, int frames, State& state) const noexcept;
    void allPass(float* samples, int frames, State& state) const noexcept;

    float cutoffHz_ = 0.0F;
    int sampleRate_ = 0;
    // Both filters share the poles.
    double b0_ = 1.0; // low-pass: b1 = 2 b0, b2 = b0
    double a1_ = 0.0;
    double a2_ = 0.0;
    std::array<State, 2> low_{}; // two equal stages
    std::array<State, MaxSpeakers> all_{};
};
