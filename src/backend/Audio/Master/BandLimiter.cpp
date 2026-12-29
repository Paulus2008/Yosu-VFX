#include "BandLimiter.h"

#include "Kaiser.h"

#include <algorithm>
#include <cmath>

void BandLimiter::configure(bool on, int sampleRate) noexcept {
    on_ = on;
    if (sampleRate == sampleRate_ || sampleRate <= 0) {
        return;
    }
    sampleRate_ = sampleRate;
    constexpr double Pi = 3.14159265358979323846;
    constexpr double Beta = 6.8; // some 70 dB down
    const double cutoff = std::clamp(20000.0 / sampleRate, 20500.0 / 48000.0, 20000.0 / 44100.0);
    std::array<double, Latency + 1> weights;
    double sum = 0.0;
    for (int tap = 0; tap <= Latency; ++tap) {
        const double t = tap - Latency;
        const double sinc = tap == Latency ? 2.0 * cutoff : std::sin(2.0 * Pi * cutoff * t) / (Pi * t);
        const double weight = sinc * kaiser(t / (Latency + 1), Beta);
        weights[static_cast<std::size_t>(tap)] = weight;
        sum += tap == Latency ? weight : 2.0 * weight;
    }
    for (std::size_t tap = 0; tap < weights.size(); ++tap) {
        weights_[tap] = static_cast<float>(weights[tap] / sum);
    }
}

void BandLimiter::process(const AudioBusView& bus, int frames) noexcept {
    std::array<float, MaximumFrames + Taps - 1> line; // oldest first
    for (int channel = 0; channel < bus.channels; ++channel) {
        std::array<float, Taps - 1>& history = history_[static_cast<std::size_t>(channel)];
        float* const samples = bus.channel(channel);
        std::copy(history.begin(), history.end(), line.begin());
        std::copy_n(samples, frames, line.begin() + history.size());
        std::copy_n(line.begin() + frames, history.size(), history.begin());
        const float* const centre = line.data() + Latency;
        const bool silent = std::all_of(line.begin(), line.begin() + frames + Taps - 1,
                                        [](float sample) { return sample == 0.0F; });
        if (!on_ || silent) {
            std::copy_n(centre, frames, samples);
            continue;
        }
        // Tap by tap over the whole block: plain loops the compiler turns into
        // vector code.
        const float middle = weights_[Latency];
        for (int frame = 0; frame < frames; ++frame) {
            samples[frame] = middle * centre[frame];
        }
        for (int tap = 0; tap < Latency; ++tap) {
            const float weight = weights_[static_cast<std::size_t>(tap)];
            const float* const early = line.data() + tap;
            const float* const late = line.data() + (Taps - 1 - tap);
            for (int frame = 0; frame < frames; ++frame) {
                samples[frame] += weight * (early[frame] + late[frame]);
            }
        }
    }
}
