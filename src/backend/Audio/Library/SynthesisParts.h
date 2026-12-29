#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

// What the bundled sounds and the music are calculated from: oscillators, noise, moving
// filters and envelopes. Used by SoundSynthesis and MusicSynthesis only.
namespace Synthesis {

inline constexpr int Rate = 48000;
inline constexpr double Tau = 6.28318530717958647692;
inline constexpr double Step = 1.0 / Rate;

// A sine (or its overtones) whose frequency may change without a click.
class Oscillator {
public:
    explicit Oscillator(double turn = 0.0) : turn_(turn) {}
    double sine(double hz) { return std::sin(Tau * advance(hz)); }
    // The first `partials` overtones falling as 1/n^tilt; none above 12 kHz.
    double rich(double hz, int partials, double tilt) {
        const double turn = advance(hz);
        double sum = 0.0;
        for (int n = 1; n <= partials && hz * n < 12000.0; ++n) {
            sum += std::sin(Tau * turn * n) * std::pow(n, -tilt);
        }
        return sum;
    }

private:
    double advance(double hz) {
        const double now = turn_;
        turn_ += hz * Step;
        turn_ -= std::floor(turn_);
        return now;
    }
    double turn_;
};

class Noise {
public:
    explicit Noise(std::uint32_t seed) : state_(seed * 2654435761U + 1U) {}
    double next() { // -1 .. 1, xorshift
        state_ ^= state_ << 13;
        state_ ^= state_ >> 17;
        state_ ^= state_ << 5;
        return static_cast<double>(state_) / 2147483648.0 - 1.0;
    }

private:
    std::uint32_t state_;
};

// A filter whose corner may move (state variable, stable at any speed).
class Sweep {
public:
    void step(double in, double hz, double q) {
        const double g = std::tan(Tau * 0.5 * std::clamp(hz, 5.0, 20000.0) * Step);
        const double k = 1.0 / q;
        const double a = 1.0 / (1.0 + g * (g + k));
        const double v3 = in - s2_;
        band_ = a * s1_ + a * g * v3;
        low_ = s2_ + g * band_;
        high_ = in - k * band_ - low_;
        s1_ = 2.0 * band_ - s1_;
        s2_ = 2.0 * low_ - s2_;
    }
    double low() const { return low_; }
    double band() const { return band_; }
    double high() const { return high_; }

private:
    double s1_ = 0.0, s2_ = 0.0, low_ = 0.0, band_ = 0.0, high_ = 0.0;
};

inline double rise(double t, double seconds) {
    const double x = std::clamp(t / seconds, 0.0, 1.0);
    return x * x * (3.0 - 2.0 * x);
}
inline double decay(double t, double seconds) { // to -60 dB
    return t < 0.0 ? 0.0 : std::exp(-6.9078 * t / seconds);
}
inline double glide(double from, double to, double t, double seconds) { // even in pitch
    return from * std::pow(to / from, std::clamp(t / seconds, 0.0, 1.0));
}
// A hit: a pitch that falls quickly to `hz`, from `t` = 0 on.
struct Thump {
    Oscillator body;
    double at(double t, double hz, double above, double fall, double length) {
        return t < 0.0 ? 0.0 : body.sine(hz + above * std::exp(-t / fall)) * rise(t, 0.002) * decay(t, length);
    }
};

} // namespace Synthesis
