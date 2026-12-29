#pragma once

#include "Dynamics.h"
#include "ParametricEq.h"
#include "SubHarmonics.h"

#include <cstdint>

// The processing of a track before its fader and panner, always in this order:
// noise gate, equalizer, compressor, sub-harmonics.
struct StripSettings {
    GateSettings gate;
    EqSettings eq;
    CompressorSettings compressor;
    SubSettings sub;

    StripSettings clamped() const noexcept { return {gate.clamped(), eq.clamped(), compressor.clamped(), sub.clamped()}; }
    bool operator==(const StripSettings& other) const noexcept {
        return gate == other.gate && eq == other.eq && compressor == other.compressor && sub == other.sub;
    }
};

// The settings for one sample rate. Made on the thread that makes the plan of
// the mix, then only read.
struct StripPlan {
    GatePlan gate;
    EqCurve eq;
    CompressorPlan compressor;
    SubPlan sub;

    static StripPlan of(const StripSettings& settings, int sampleRate) noexcept;
    bool isOff() const noexcept { return !gate.on && eq.isFlat() && !compressor.settings.on && !sub.on; }
};

// What the processing of one track remembers from block to block. It belongs
// to whoever mixes, not to the plan, so a new plan goes on where the last one
// was. A block that does not follow the last one starts from silence. No
// allocation after the constructor.
class ChannelStrip final {
public:
    // Smallest gains of the block, linear.
    struct Reduction {
        float gate = 1.0F;
        float compressor = 1.0F;
    };

    // Says which block comes now; true if process() has something to do in it,
    // also without a sound to work on (what a filter still rings).
    bool begin(const StripPlan& plan, std::int64_t sample, int frames) noexcept;
    // What the sound of the track is made of; another kind starts from silence.
    // It stays after the last clip, for what still rings.
    void setSource(const StripPlan& plan, const SourceChannels& source) noexcept;
    const SourceChannels& source() const noexcept { return source_; }
    // `bus`: the channels of the source, one for a mono file. `sounding`:
    // whether the frames hold anything but silence. In place; `lfe` is
    // overwritten with the share for the LFE channel.
    Reduction process(const StripPlan& plan, const AudioBusView& bus, int frames, bool sounding, float* lfe) noexcept;

private:
    // Longer than any filter here rings: a bell of +24 dB with a Q of 16 at
    // 20 Hz loses 8.7 dB per second.
    static constexpr int TailFrames = 16 * 192000;

    void reset(const StripPlan& plan) noexcept;

    NoiseGate gate_;
    EqFilter eq_;
    Compressor compressor_;
    SubHarmonics sub_;
    std::int64_t next_ = INT64_MIN;
    int quiet_ = TailFrames; // frames since the last sound
    SourceChannels source_;
};
