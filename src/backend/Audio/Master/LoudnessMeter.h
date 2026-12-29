#pragma once

#include "TruePeak.h"

#include <array>
#include <cstdint>

// What a meter shows; -HugeLoudness while there is nothing to measure.
struct Loudness {
    float integrated = -HugeLoudness; // LUFS, gated, since the last reset
    float shortTerm = -HugeLoudness;  // LUFS over the last 3 s
    float truePeak = -HugeLoudness;   // dBTP, highest since the last reset

    static constexpr float HugeLoudness = 1000.0F;
    // Whether `value` is a measurement.
    static bool isValid(float value) noexcept { return value > -HugeLoudness; }
};

// Loudness after ITU-R BS.1770-4 / EBU R 128: K-weighting, blocks of 400 ms
// with 75 % overlap, gates at -70 LUFS and 10 LU below the mean. Channels
// weigh by the direction of their speaker (table 4 of the standard): 1.41
// between 60 and 120 degrees at ear height, 1 elsewhere, height speakers
// included; the LFE does not count, but its true peak does.
//
// The blocks go into a histogram of 0.1 LU steps that keeps their exact
// energy, so the memory does not grow with the length. No allocation: it
// runs on the audio thread.
class LoudnessMeter final {
public:
    void configure(SpeakerLayout layout, int sampleRate) noexcept; // resets
    void reset() noexcept;
    // Drops the filters and the open block, keeps the result: the playhead
    // jumped.
    void interrupt() noexcept;
    void process(const AudioBusView& bus, int frames) noexcept;
    Loudness result() const noexcept;

private:
    struct Biquad {
        double b0 = 1.0, b1 = 0.0, b2 = 0.0, a1 = 0.0, a2 = 0.0;
    };
    static constexpr int StepsPerBlock = 4;  // 400 ms
    static constexpr int ShortTermSteps = 30; // 3 s
    static constexpr int Bins = 800;          // -70 .. +10 LUFS
    static constexpr double FloorLufs = -70.0;

    void endStep() noexcept;
    double meanOf(int steps) const noexcept; // energy of the last steps

    std::array<Biquad, 2> filters_{};
    std::array<float, MaxSpeakers> weights_{};
    std::array<std::array<std::array<double, 2>, 2>, MaxSpeakers> state_{};
    int stepFrames_ = 4800; // 100 ms
    int framesInStep_ = 0;
    double stepEnergy_ = 0.0;
    std::array<double, ShortTermSteps> steps_{};
    int stepCount_ = 0; // since the last interruption
    int nextStep_ = 0;
    std::array<double, Bins> binEnergy_{};
    std::array<std::uint32_t, Bins> binCount_{};
    TruePeakDetector peaks_;
    float truePeak_ = 0.0F;
    Loudness result_;
};
