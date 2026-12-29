#pragma once

#include "backend/Audio/Spatial/SpeakerLayout.h"

#include <array>

// Takes away what lies between hearing and half the sample rate, before the
// limiter: there is no agreed peak between samples so close to half the rate,
// every meter reads another one. Linear phase, -6 dB at 20.5 kHz for 48 kHz
// and flat up to 19.6 kHz; at higher rates the edge moves up with the rate
// (41 kHz for 96 kHz), at 44.1 kHz it is 20 kHz.
//
// Linear, so filtered stems still add up to the filtered mix. No allocation.
class BandLimiter final {
public:
    static constexpr int MaximumFrames = 1024; // per call
    static constexpr int Taps = 127;
    // Late by this much, switched on or off.
    static constexpr int Latency = Taps / 2;

    // Off: a delay that keeps every bit. Keeps the state.
    void configure(bool on, int sampleRate) noexcept;
    void reset() noexcept { history_ = {}; }
    void process(const AudioBusView& bus, int frames) noexcept; // in place

private:
    bool on_ = false;
    int sampleRate_ = 0;
    std::array<float, Latency + 1> weights_{}; // symmetric: the outer tap first
    std::array<std::array<float, Taps - 1>, MaxSpeakers> history_{};
};
