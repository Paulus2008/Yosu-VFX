#pragma once

#include "Biquad.h"

#include "backend/Audio/Spatial/SpeakerLayout.h"

#include <array>
#include <cstdint>

// The equalizer of a track or of the master: a low cut, four full bands and a
// high cut.
struct EqBand {
    enum class Shape : std::uint8_t { Bell, LowShelf, HighShelf }; // of the full bands

    bool on = false;
    float hz = 1000.0F;
    float gainDb = 0.0F; // full bands
    float q = 0.7F;      // full bands
    Shape shape = Shape::Bell;
    int slope = 12; // cuts: 12, 24 or 48 dB per octave (Butterworth)

    bool operator==(const EqBand& other) const noexcept {
        return on == other.on && hz == other.hz && gainDb == other.gainDb && q == other.q && shape == other.shape &&
               slope == other.slope;
    }
};

struct EqSettings {
    static constexpr int Bands = 6;
    static constexpr int LowCut = 0;
    static constexpr int HighCut = 5;
    static constexpr float MaximumGainDb = 24.0F;
    static constexpr float MinimumQ = 0.1F;
    static constexpr float MaximumQ = 16.0F;
    static constexpr bool isCut(int band) noexcept { return band == LowCut || band == HighCut; }
    // Frequencies a band can have.
    static std::array<float, 2> range(int band) noexcept;

    std::array<EqBand, Bands> bands{{{false, 80.0F}, {false, 120.0F}, {false, 500.0F}, {false, 2500.0F},
                                     {false, 8000.0F}, {false, 18000.0F}}};

    EqSettings clamped() const noexcept;
    bool operator==(const EqSettings& other) const noexcept { return bands == other.bands; }
};

// The settings as filters for one sample rate. Every section has its place,
// one that does nothing is the identity: so any two curves can be blended.
struct EqCurve {
    static constexpr int CutSections = 4; // 48 dB per octave
    static constexpr int Sections = 2 * CutSections + EqSettings::Bands - 2;

    std::array<Biquad, Sections> sections{};
    std::uint16_t active = 0; // sections that do anything, by bit

    static EqCurve of(const EqSettings& settings, int sampleRate) noexcept;
    // Only what band `band` works on, to find a place by ear.
    static EqCurve audition(const EqSettings& settings, int band, int sampleRate) noexcept;

    bool isFlat() const noexcept { return active == 0; }
    double gainDb(double hz, int sampleRate) const noexcept;
    bool operator==(const EqCurve& other) const noexcept { return active == other.active && sections == other.sections; }
};

// The filters at work on up to `MaxSourceChannels` channels. A new curve is
// reached in RampFrames, without a click: coefficients on the line between two
// stable sections are stable. Linear, so filtered stems still add up to the
// filtered mix. No allocation.
class EqFilter final {
public:
    static constexpr int RampFrames = 1024;

    // Silence behind it, and `curve` holds at once.
    void reset(const EqCurve& curve) noexcept;
    // Nothing left to do for a flat curve.
    bool isFlat() const noexcept { return ramped_ >= RampFrames && goal_.isFlat(); }
    void process(const EqCurve& curve, const AudioBusView& bus, int frames) noexcept; // in place

private:
    void run(const EqCurve& curve, const AudioBusView& bus, int from, int frames) noexcept;

    static constexpr int RampStep = 32;
    std::array<std::array<BiquadState, EqCurve::Sections>, MaxSourceChannels> state_{};
    EqCurve from_;
    EqCurve goal_;
    int ramped_ = RampFrames; // frames of the way from from_ to goal_
};
