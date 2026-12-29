#include "MasterLimiter.h"

#include <algorithm>
#include <cmath>

namespace {

constexpr int Taps = TruePeakDetector::Taps;
constexpr double Lookahead1 = 0.0015;
constexpr double Lookahead2 = 0.0005;
constexpr double Release1 = 0.05;
constexpr double Release2 = 0.02;
// Below the ceiling, -0.14 dB: what lies between eight points per sample, what
// the moving gain of stage 2 adds, and how much higher the filter printed in
// BS.1770 reads than an ideal one (measured: audio_master_tests).
constexpr float Limit = 0.984011F;

int lookaheadFrames(double seconds, int sampleRate) noexcept {
    return std::max(8, static_cast<int>(std::lround(sampleRate * seconds)));
}

} // namespace

void MasterLimiter::Stage::configure(int frames, double releaseSeconds, int sampleRate) noexcept {
    lookahead = frames;
    // Held over the look-ahead and all samples the detected peak rests on.
    envelope.configure(frames, frames + Taps + 1, releaseSeconds, sampleRate);
    reset();
}

void MasterLimiter::Stage::reset() noexcept {
    peaks.reset();
    envelope.reset();
}

const float* MasterLimiter::Stage::detect(const AudioBusView& bus, int frames,
                                          float limit) noexcept {
    std::array<float, MaximumFrames> found;
    std::fill_n(found.begin(), frames, 0.0F);
    if (limit > 0.0F) {
        for (int channel = 0; channel < bus.channels; ++channel) {
            peaks.process(channel, bus.channel(channel), frames, found.data(), limit);
        }
    }
    const bool quiet =
        limit <= 0.0F || *std::max_element(found.begin(), found.begin() + frames) <= limit;
    if (quiet && envelope.isIdle()) {
        return nullptr;
    }
    for (int frame = 0; frame < frames; ++frame) {
        const auto at = static_cast<std::size_t>(frame);
        gain[at] = envelope.next(!quiet && found[at] > limit ? limit / found[at] : 1.0F);
    }
    return gain.data();
}

MasterLimiter::MasterLimiter()
    : delay_(MaxSpeakers, MaximumLatency, MaximumFrames),
      between_(static_cast<std::size_t>(MaxSpeakers) * MaximumFrames) {
    configure(48000);
}

int MasterLimiter::latencyFor(int sampleRate) noexcept {
    return lookaheadFrames(Lookahead1, sampleRate) + lookaheadFrames(Lookahead2, sampleRate) +
           2 * Taps;
}

void MasterLimiter::configure(int sampleRate) noexcept {
    first_.configure(lookaheadFrames(Lookahead1, sampleRate), Release1, sampleRate);
    second_.configure(lookaheadFrames(Lookahead2, sampleRate), Release2, sampleRate);
    delay_.setDelay(first_.latency());
    reset();
}

void MasterLimiter::reset() noexcept {
    first_.reset();
    second_.reset();
    delay_.reset();
    late_.fill(1.0F);
    lateOpen_ = second_.latency();
    reduction_ = 1.0F;
}

const float* MasterLimiter::detect(const AudioBusView& bus, int frames, float ceiling) noexcept {
    reduction_ = 1.0F;
    const float* const coarse = first_.detect(bus, frames, ceiling * Limit);
    // Stage 2 hears the late bus with the gain of stage 1.
    const AudioBusView between{between_.data(), bus.channels, MaximumFrames};
    for (int channel = 0; channel < bus.channels; ++channel) {
        std::copy_n(bus.channel(channel), frames, between.channel(channel));
    }
    delay_.process(between, frames, coarse);
    const float* const fine = second_.detect(between, frames, ceiling * Limit);

    const int late = second_.latency();
    if (!coarse && !fine && lateOpen_ >= late) {
        return nullptr;
    }
    if (coarse) {
        std::copy_n(coarse, frames, late_.begin() + late);
    } else {
        std::fill_n(late_.begin() + late, frames, 1.0F);
    }
    for (int frame = 0; frame < frames; ++frame) {
        const auto at = static_cast<std::size_t>(frame);
        gain_[at] = late_[at] * (fine ? fine[at] : 1.0F);
        reduction_ = std::min(reduction_, gain_[at]);
    }
    std::copy(late_.begin() + frames, late_.begin() + frames + late, late_.begin());
    lateOpen_ = coarse ? 0 : std::min(late, lateOpen_ + frames);
    return gain_.data();
}
