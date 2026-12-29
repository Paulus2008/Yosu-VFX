#include "LfeCrossover.h"

#include <cmath>

namespace {

// A run-out filter ends in zeros, not in denormal numbers.
std::array<double, 2> settled(double z1, double z2) noexcept {
    const bool ended = std::abs(z1) < 1e-15 && std::abs(z2) < 1e-15;
    return ended ? std::array<double, 2>{0.0, 0.0} : std::array<double, 2>{z1, z2};
}

} // namespace

void LfeCrossover::configure(float cutoffHz, int sampleRate) noexcept {
    if (cutoffHz == cutoffHz_ && sampleRate == sampleRate_) {
        return;
    }
    cutoffHz_ = cutoffHz;
    sampleRate_ = sampleRate;
    reset();
    if (cutoffHz <= 0.0F || sampleRate <= 0) {
        return;
    }
    // Butterworth low-pass by the bilinear transform, prewarped.
    const double k = std::tan(3.14159265358979323846 * cutoffHz / sampleRate);
    const double root2 = std::sqrt(2.0);
    const double scale = 1.0 / (1.0 + root2 * k + k * k);
    b0_ = k * k * scale;
    a1_ = 2.0 * (k * k - 1.0) * scale;
    a2_ = (1.0 - root2 * k + k * k) * scale;
}

void LfeCrossover::reset() noexcept {
    low_ = {};
    all_ = {};
}

void LfeCrossover::lowPass(float* samples, int frames, State& state) const noexcept {
    double z1 = state[0];
    double z2 = state[1];
    for (int frame = 0; frame < frames; ++frame) {
        const double in = samples[frame] * b0_;
        const double out = in + z1;
        z1 = 2.0 * in - a1_ * out + z2;
        z2 = in - a2_ * out;
        samples[frame] = static_cast<float>(out);
    }
    state = settled(z1, z2);
}

// (a2 + a1 z^-1 + z^-2) / (1 + a1 z^-1 + a2 z^-2)
void LfeCrossover::allPass(float* samples, int frames, State& state) const noexcept {
    double z1 = state[0];
    double z2 = state[1];
    for (int frame = 0; frame < frames; ++frame) {
        const double in = samples[frame];
        const double out = a2_ * in + z1;
        z1 = a1_ * (in - out) + z2;
        z2 = in - a2_ * out;
        samples[frame] = static_cast<float>(out);
    }
    state = settled(z1, z2);
}

void LfeCrossover::process(const AudioBusView& bus, int lfeChannel, int frames) noexcept {
    if (cutoffHz_ <= 0.0F) {
        return;
    }
    for (int channel = 0; channel < bus.channels; ++channel) {
        if (channel == lfeChannel) {
            lowPass(bus.channel(channel), frames, low_[0]);
            lowPass(bus.channel(channel), frames, low_[1]);
        } else {
            allPass(bus.channel(channel), frames, all_[static_cast<std::size_t>(channel)]);
        }
    }
}
