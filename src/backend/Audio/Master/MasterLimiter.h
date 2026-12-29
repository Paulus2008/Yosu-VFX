#pragma once

#include "BusDelay.h"
#include "GainEnvelope.h"
#include "TruePeak.h"

#include <array>

// Gain of the true-peak limiter of the master: keeps a bus under a ceiling in
// dBTP. All channels get the same gain, so the image does not move on a peak;
// while nothing comes near the ceiling the samples pass bit for bit.
//
// It keeps its promise for a bus without content close to half the sample
// rate: BandLimiter comes before it.
//
//   stage 1   falls within 1.5 ms before a peak and recovers in some 50 ms
//   stage 2   measures what stage 1 lets out and takes back the rest: a gain
//             that moves shifts peaks a little
//
// Both stages are gains, not a clipper on the samples: a clipper overshoots
// again when it is brought back to the sample rate, and could not be shared.
// The gain belongs to the bus latency() frames late (BusDelay), with the
// limiter on or off: who mixes starts that much earlier, so nothing moves on
// the timeline (AudioMixer, OfflineMix). One gain can so serve more than one
// bus: stems, the bed and objects of an ADM file. No lock; memory is taken
// once, by the constructor.
class MasterLimiter final {
public:
    static constexpr int MaximumFrames = TruePeakDetector::MaximumFrames; // per call
    static constexpr int MaximumLatency = 512;

    MasterLimiter();

    // Clears the state; at most 192 kHz.
    void configure(int sampleRate) noexcept;
    void reset() noexcept;
    int latency() const noexcept { return first_.latency() + second_.latency(); }
    static int latencyFor(int sampleRate) noexcept;

    // Listens to the bus and returns the gain of the next `frames` frames of
    // the late bus (null: all 1). `ceiling` linear, 0 = off.
    const float* detect(const AudioBusView& bus, int frames, float ceiling) noexcept;
    // Smallest gain of the last detect().
    float reduction() const noexcept { return reduction_; }

private:
    struct Stage {
        int lookahead = 0;
        TruePeakDetector peaks;
        GainEnvelope envelope;
        std::array<float, MaximumFrames> gain;

        int latency() const noexcept { return lookahead + TruePeakDetector::Taps; }
        void configure(int frames, double releaseSeconds, int sampleRate) noexcept;
        void reset() noexcept;
        // Null: all 1. `limit` 0: lets everything pass.
        const float* detect(const AudioBusView& bus, int frames, float limit) noexcept;
    };

    Stage first_;
    Stage second_;
    BusDelay delay_;              // the bus as stage 1 lets it out
    std::vector<float> between_;
    // Gain of stage 1, late by stage 2.
    std::array<float, MaximumFrames + MaximumLatency> late_{};
    std::array<float, MaximumFrames> gain_{};
    int lateOpen_ = 0; // frames of late_ that are 1 for sure
    float reduction_ = 1.0F;
};
