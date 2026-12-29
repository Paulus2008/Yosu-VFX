#pragma once

#include <array>

// One filter section of 2nd order in double precision: 20 Hz at 192 kHz puts
// the poles so close to 1 that single precision would move them. a0 is 1.
struct Biquad {
    double b0 = 1.0;
    double b1 = 0.0;
    double b2 = 0.0;
    double a1 = 0.0;
    double a2 = 0.0;

    bool isIdentity() const noexcept { return b0 == 1.0 && b1 == 0.0 && b2 == 0.0 && a1 == 0.0 && a2 == 0.0; }
    bool operator==(const Biquad& other) const noexcept {
        return b0 == other.b0 && b1 == other.b1 && b2 == other.b2 && a1 == other.a1 && a2 == other.a2;
    }

    // By the bilinear transform, prewarped at `hz` (kept below half the rate).
    static Biquad lowPass(double hz, double q, int sampleRate) noexcept;
    static Biquad highPass(double hz, double q, int sampleRate) noexcept;
    static Biquad bandPass(double hz, double q, int sampleRate) noexcept; // 0 dB at `hz`
    static Biquad bell(double hz, double q, double gainDb, int sampleRate) noexcept;
    static Biquad lowShelf(double hz, double q, double gainDb, int sampleRate) noexcept;
    static Biquad highShelf(double hz, double q, double gainDb, int sampleRate) noexcept;

    // |H|^2 at `hz`.
    double power(double hz, int sampleRate) const noexcept;
};

// What a section remembers (transposed direct form II).
struct BiquadState {
    double z1 = 0.0;
    double z2 = 0.0;

    double step(const Biquad& filter, double in) noexcept {
        const double out = filter.b0 * in + z1;
        z1 = filter.b1 * in - filter.a1 * out + z2;
        z2 = filter.b2 * in - filter.a2 * out;
        return out;
    }
    // A filter that has run out ends in zeros, not in denormal numbers.
    void settle() noexcept {
        if (z1 < 1e-15 && z1 > -1e-15 && z2 < 1e-15 && z2 > -1e-15) {
            z1 = 0.0;
            z2 = 0.0;
        }
    }
};

// Butterworth: the Q of section `section` of a filter of order 2 * sections.
double butterworthQ(int section, int sections) noexcept;
