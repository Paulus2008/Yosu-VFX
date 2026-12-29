#include "LoudnessMeter.h"

#include <algorithm>
#include <cmath>

namespace {

constexpr double Pi = 3.14159265358979323846;

double lufsOf(double energy) {
    return -0.691 + 10.0 * std::log10(energy);
}

float weightOf(const Speaker& speaker) {
    if (speaker.lowFrequency) {
        return 0.0F;
    }
    const float side = std::abs(speaker.azimuth);
    return speaker.elevation < 30.0F && side >= 60.0F && side <= 120.0F ? 1.41F : 1.0F;
}

} // namespace

void LoudnessMeter::configure(SpeakerLayout layout, int sampleRate) noexcept {
    const SpeakerLayoutInfo& info = speakerLayoutInfo(layout);
    for (std::size_t channel = 0; channel < weights_.size(); ++channel) {
        weights_[channel] =
            channel < static_cast<std::size_t>(info.channels) ? weightOf(info.speakers[channel]) : 0.0F;
    }
    stepFrames_ = std::max(1, sampleRate / 10);
    // The two filters of the standard (given for 48 kHz) at any rate: the
    // analogue prototypes they come from, through the bilinear transform.
    {
        const double k = std::tan(Pi * 1681.974450955533 / sampleRate);
        const double q = 0.7071752369554196;
        const double high = std::pow(10.0, 3.999843853973347 / 20.0);
        const double band = std::pow(high, 0.4996667741545416);
        const double scale = 1.0 / (1.0 + k / q + k * k);
        filters_[0] = {(high + band * k / q + k * k) * scale, 2.0 * (k * k - high) * scale,
                       (high - band * k / q + k * k) * scale, 2.0 * (k * k - 1.0) * scale,
                       (1.0 - k / q + k * k) * scale};
    }
    {
        const double k = std::tan(Pi * 38.13547087602444 / sampleRate);
        const double q = 0.5003270373238773;
        const double scale = 1.0 / (1.0 + k / q + k * k);
        filters_[1] = {1.0, -2.0, 1.0, 2.0 * (k * k - 1.0) * scale, (1.0 - k / q + k * k) * scale};
    }
    reset();
}

void LoudnessMeter::interrupt() noexcept {
    state_ = {};
    framesInStep_ = 0;
    stepEnergy_ = 0.0;
    stepCount_ = 0;
    nextStep_ = 0;
    peaks_.reset();
}

void LoudnessMeter::reset() noexcept {
    interrupt();
    binEnergy_.fill(0.0);
    binCount_.fill(0);
    truePeak_ = 0.0F;
    result_ = Loudness();
}

double LoudnessMeter::meanOf(int steps) const noexcept {
    double sum = 0.0;
    for (int back = 1; back <= steps; ++back) {
        sum += steps_[static_cast<std::size_t>((nextStep_ - back + ShortTermSteps) % ShortTermSteps)];
    }
    return sum / steps;
}

void LoudnessMeter::endStep() noexcept {
    steps_[static_cast<std::size_t>(nextStep_)] = stepEnergy_ / stepFrames_;
    nextStep_ = (nextStep_ + 1) % ShortTermSteps;
    stepCount_ = std::min(stepCount_ + 1, ShortTermSteps);
    stepEnergy_ = 0.0;
    framesInStep_ = 0;
    // Shorter material shows what there is so far.
    const double recent = meanOf(stepCount_);
    result_.shortTerm = recent > 1e-10 ? static_cast<float>(lufsOf(recent)) : -Loudness::HugeLoudness;
    if (stepCount_ < StepsPerBlock) {
        return;
    }
    const double energy = meanOf(StepsPerBlock);
    const double level = energy > 0.0 ? lufsOf(energy) : -1000.0;
    if (level < FloorLufs) {
        return;
    }
    const auto bin = static_cast<std::size_t>(
        std::min(Bins - 1, static_cast<int>((level - FloorLufs) * 10.0)));
    binEnergy_[bin] += energy;
    ++binCount_[bin];
    double sum = 0.0;
    double count = 0.0;
    for (std::size_t index = 0; index < binEnergy_.size(); ++index) {
        sum += binEnergy_[index];
        count += binCount_[index];
    }
    const double gate = lufsOf(sum / count) - 10.0;
    // The bin the gate falls into counts by the mean of its blocks.
    sum = count = 0.0;
    const int first = std::max(0, static_cast<int>(std::floor((gate - FloorLufs) * 10.0)));
    for (auto index = static_cast<std::size_t>(first); index < binEnergy_.size(); ++index) {
        if (binCount_[index] > 0 && lufsOf(binEnergy_[index] / binCount_[index]) > gate) {
            sum += binEnergy_[index];
            count += binCount_[index];
        }
    }
    if (count > 0.0) {
        result_.integrated = static_cast<float>(lufsOf(sum / count));
    }
}

void LoudnessMeter::process(const AudioBusView& bus, int frames) noexcept {
    std::array<float, TruePeakDetector::MaximumFrames> peaks;
    std::fill_n(peaks.begin(), frames, 0.0F);
    for (int channel = 0; channel < bus.channels; ++channel) {
        peaks_.process(channel, bus.channel(channel), frames, peaks.data(), truePeak_);
    }
    truePeak_ = std::max(truePeak_, *std::max_element(peaks.begin(), peaks.begin() + frames));
    result_.truePeak = truePeak_ > 0.0F ? 20.0F * std::log10(truePeak_) : -Loudness::HugeLoudness;

    for (int done = 0; done < frames;) {
        const int count = std::min(frames - done, stepFrames_ - framesInStep_);
        for (int channel = 0; channel < bus.channels; ++channel) {
            const auto at = static_cast<std::size_t>(channel);
            if (weights_[at] == 0.0F) {
                continue;
            }
            const float* samples = bus.channel(channel) + done;
            const Biquad shelf = filters_[0];
            const Biquad cut = filters_[1];
            auto state = state_[at];
            double energy = 0.0;
            for (int frame = 0; frame < count; ++frame) {
                const double in = samples[frame];
                const double middle = shelf.b0 * in + state[0][0];
                state[0][0] = shelf.b1 * in - shelf.a1 * middle + state[0][1];
                state[0][1] = shelf.b2 * in - shelf.a2 * middle;
                const double out = middle + state[1][0];
                state[1][0] = cut.b1 * middle - cut.a1 * out + state[1][1];
                state[1][1] = middle - cut.a2 * out;
                energy += out * out;
            }
            // Run-out filters end in zeros, not in denormal numbers.
            if (energy < 1e-25) {
                state = {};
            }
            state_[at] = state;
            stepEnergy_ += energy * weights_[at];
        }
        framesInStep_ += count;
        done += count;
        if (framesInStep_ == stepFrames_) {
            endStep();
        }
    }
}

Loudness LoudnessMeter::result() const noexcept {
    return result_;
}
