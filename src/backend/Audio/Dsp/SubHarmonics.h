#pragma once

#include "Biquad.h"

#include "backend/Audio/Spatial/SpeakerLayout.h"

// Makes a sound deeper than it is: from what it has between 40 and 160 Hz, the
// same one and two octaves lower. A divider turns the sign of the wave at
// every second upward zero crossing. That is where the wave is zero, so there
// is no step; the result follows the level of the sound and stays locked to
// its phase. A low-pass takes away the overtones of the division.
struct SubSettings {
    static constexpr float OffDb = -60.0F;

    bool on = false;
    float octave1Db = 0.0F;    // OffDb .. +12
    float octave2Db = OffDb;   // OffDb .. +12
    float drive = 0.0F;        // 0 .. 1: saturation, for small speakers too
    float crossoverHz = 90.0F; // 60 .. 150
    float mix = 0.5F;          // 0: only the sound, 0.5: both in full, 1: only the sub
    float lfeDb = OffDb;       // OffDb .. +12: the sub to the LFE channel as well

    SubSettings clamped() const noexcept;
    bool operator==(const SubSettings& other) const noexcept {
        return on == other.on && octave1Db == other.octave1Db && octave2Db == other.octave2Db && drive == other.drive &&
               crossoverHz == other.crossoverHz && mix == other.mix && lfeDb == other.lfeDb;
    }
};

struct SubPlan {
    bool on = false;
    Biquad lowEdge;                  // 40 Hz
    std::array<Biquad, 2> highEdge;  // 160 Hz
    std::array<Biquad, 2> crossover;
    float octave1 = 0.0F; // linear, all of them
    float octave2 = 0.0F;
    float drive = 1.0F;   // into the saturation, 1: none
    float bias = 0.0F;
    float dry = 1.0F;
    float wet = 0.0F;
    float lfe = 0.0F;
    float glide = 0.0F; // of these three, 5 ms
    float envelope = 0.0F;
    double blockDc = 0.0;

    static SubPlan of(const SubSettings& settings, int sampleRate) noexcept;
};

class SubHarmonics final {
public:
    void reset(const SubPlan& plan) noexcept {
        *this = SubHarmonics();
        dry_ = plan.dry;
        wet_ = plan.wet;
        lfe_ = plan.lfe;
    }
    // Switched off, and the last of it has faded.
    bool isIdle(const SubPlan& plan) const noexcept {
        return !plan.on && wet_ < 1e-5F && lfe_ < 1e-5F && dry_ > 0.9999F;
    }
    // In place: the sub goes to the first two channels alike. `lfe` gets its
    // share for the LFE channel (overwritten).
    void process(const SubPlan& plan, const AudioBusView& bus, int frames, float* lfe) noexcept;

private:
    struct Divider {
        double envelope = 0.0;
        double sign = 1.0;
        bool armed = false; // was clearly below zero since the last turn

        double step(double in, double fall) noexcept;
    };
    BiquadState lowEdge_;
    std::array<BiquadState, 2> highEdge_;
    Divider first_;
    std::array<BiquadState, 2> between_; // the clean octave the second divides
    Divider second_;
    std::array<BiquadState, 2> crossover_;
    float dry_ = 1.0F;
    float wet_ = 0.0F;
    float lfe_ = 0.0F;
    double dcIn_ = 0.0;
    double dcOut_ = 0.0;
};
