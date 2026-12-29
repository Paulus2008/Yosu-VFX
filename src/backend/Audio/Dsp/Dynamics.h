#pragma once

#include "backend/Audio/Spatial/SpeakerLayout.h"

#include <cmath>

// Noise gate and compressor of a channel strip. All channels of a track share
// one gain, taken from the loudest of them, so the image does not move. Both
// run sample by sample: the result does not depend on how a caller cuts its
// blocks. No look-ahead, so no latency. Switched off they glide to a gain of 1
// and are idle then. No allocation.

struct GateSettings {
    bool on = false;
    float thresholdDb = -50.0F; // -80 .. 0
    float attackMs = 1.0F;      // 0.1 .. 100
    float holdMs = 80.0F;       // 0 .. 1000
    float releaseMs = 150.0F;   // 10 .. 2000
    float rangeDb = -60.0F;     // -80 .. 0: what a closed gate lets through

    GateSettings clamped() const noexcept;
    bool operator==(const GateSettings& other) const noexcept {
        return on == other.on && thresholdDb == other.thresholdDb && attackMs == other.attackMs &&
               holdMs == other.holdMs && releaseMs == other.releaseMs && rangeDb == other.rangeDb;
    }
};

struct CompressorSettings {
    bool on = false;
    float thresholdDb = -20.0F; // -60 .. 0
    float ratio = 3.0F;         // 1 .. 20
    float kneeDb = 6.0F;        // 0 .. 24: width of the bend around the threshold
    float attackMs = 10.0F;     // 0.1 .. 100
    float releaseMs = 120.0F;   // 10 .. 1000
    // Gives back half of what a signal at 0 dBFS loses.
    bool autoMakeup = true;

    CompressorSettings clamped() const noexcept;
    // What a steady `levelDb` loses, in dB (>= 0).
    float reductionDb(float levelDb) const noexcept;
    float makeupDb() const noexcept { return autoMakeup ? reductionDb(0.0F) * 0.5F : 0.0F; }
    bool operator==(const CompressorSettings& other) const noexcept {
        return on == other.on && thresholdDb == other.thresholdDb && ratio == other.ratio && kneeDb == other.kneeDb &&
               attackMs == other.attackMs && releaseMs == other.releaseMs && autoMakeup == other.autoMakeup;
    }
};

// The settings in the numbers of the inner loop, for one sample rate.
struct GatePlan {
    bool on = false;
    float open = 0.0F;  // linear level that opens it
    float close = 0.0F; // 4 dB lower: it does not flutter around the threshold
    float floor = 1.0F;
    float attack = 0.0F; // share of the way left after a sample
    float release = 0.0F;
    int holdFrames = 0;

    static GatePlan of(const GateSettings& settings, int sampleRate) noexcept;
};

struct CompressorPlan {
    CompressorSettings settings;
    float quiet = 0.0F; // linear: below it nothing happens
    float attack = 0.0F;
    float release = 0.0F;
    float makeup = 1.0F;
    float glide = 0.0F; // of the makeup, 5 ms

    static CompressorPlan of(const CompressorSettings& settings, int sampleRate) noexcept;
};

class NoiseGate final {
public:
    void reset(const GatePlan& plan) noexcept {
        *this = NoiseGate();
        gain_ = plan.floor;
    }
    bool isIdle(const GatePlan& plan) const noexcept { return !plan.on && gain_ > 0.9999F; }
    // In place; returns the smallest gain.
    float process(const GatePlan& plan, const AudioBusView& bus, int frames) noexcept;

private:
    float gain_ = 1.0F;
    int held_ = 0; // frames the gate stays open without a signal
    bool open_ = false;
};

class Compressor final {
public:
    void reset(const CompressorPlan& plan) noexcept {
        *this = Compressor();
        makeup_ = plan.makeup;
    }
    bool isIdle(const CompressorPlan& plan) const noexcept {
        return !plan.settings.on && reductionDb_ == 0.0F && std::abs(makeup_ - 1.0F) < 1e-4F;
    }
    // In place; returns the smallest gain, without the makeup.
    float process(const CompressorPlan& plan, const AudioBusView& bus, int frames) noexcept;

private:
    float peakDb_ = 0.0F;      // wanted reduction, falls with the release
    float reductionDb_ = 0.0F; // the same, reached with the attack
    float makeup_ = 1.0F;
};
