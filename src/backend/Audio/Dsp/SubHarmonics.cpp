#include "SubHarmonics.h"

#include <algorithm>
#include <cmath>

namespace {

float level(float decibels) noexcept {
    return decibels <= SubSettings::OffDb ? 0.0F : std::pow(10.0F, decibels / 20.0F);
}

// A sine whose sign turns every period has 8 / (3 pi) of its size an octave
// below.
constexpr double DividerGain = 3.0 * 3.14159265358979323846 / 8.0;

} // namespace

SubSettings SubSettings::clamped() const noexcept {
    return {on, std::clamp(octave1Db, OffDb, 12.0F), std::clamp(octave2Db, OffDb, 12.0F), std::clamp(drive, 0.0F, 1.0F),
            std::clamp(crossoverHz, 60.0F, 150.0F), std::clamp(mix, 0.0F, 1.0F), std::clamp(lfeDb, OffDb, 12.0F)};
}

SubPlan SubPlan::of(const SubSettings& settings, int sampleRate) noexcept {
    SubPlan plan;
    plan.on = settings.on;
    plan.lowEdge = Biquad::highPass(40.0, butterworthQ(0, 1), sampleRate);
    for (int section = 0; section < 2; ++section) {
        const auto at = static_cast<std::size_t>(section);
        plan.highEdge[at] = Biquad::lowPass(160.0, butterworthQ(section, 2), sampleRate);
        plan.crossover[at] = Biquad::lowPass(settings.crossoverHz, butterworthQ(section, 2), sampleRate);
    }
    plan.octave1 = level(settings.octave1Db);
    plan.octave2 = level(settings.octave2Db);
    plan.drive = 1.0F + 9.0F * settings.drive;
    plan.bias = 0.25F * settings.drive; // uneven, as a tube is: even overtones
    if (settings.on) {
        plan.dry = std::min(1.0F, 2.0F * (1.0F - settings.mix));
        plan.wet = std::min(1.0F, 2.0F * settings.mix);
        plan.lfe = level(settings.lfeDb);
    }
    plan.glide = std::exp(-1.0F / (0.005F * static_cast<float>(sampleRate)));
    plan.envelope = std::exp(-1.0F / (0.05F * static_cast<float>(sampleRate)));
    plan.blockDc = std::exp(-2.0 * 3.14159265358979323846 * 3.0 / sampleRate);
    return plan;
}

double SubHarmonics::Divider::step(double in, double fall) noexcept {
    envelope = std::max(std::abs(in), envelope * fall);
    if (in < -0.1 * envelope) {
        armed = true;
    } else if (armed && in >= 0.0) {
        armed = false;
        sign = -sign;
    }
    return in * sign * DividerGain;
}

void SubHarmonics::process(const SubPlan& plan, const AudioBusView& bus, int frames, float* lfe) noexcept {
    const float share = 1.0F / static_cast<float>(bus.channels);
    const double bent = std::tanh(static_cast<double>(plan.bias));
    // A small sound comes out as loud as it went in, a full one saturates.
    const double back = plan.drive > 1.0F ? 1.0 / std::sqrt(static_cast<double>(plan.drive)) : 1.0;
    for (int frame = 0; frame < frames; ++frame) {
        double in = 0.0;
        for (int channel = 0; channel < bus.channels; ++channel) {
            in += bus.channel(channel)[frame];
        }
        in = highEdge_[1].step(plan.highEdge[1], highEdge_[0].step(plan.highEdge[0], lowEdge_.step(plan.lowEdge, in * share)));
        const double lower = first_.step(in, plan.envelope);
        const double clean = between_[1].step(plan.crossover[1], between_[0].step(plan.crossover[0], lower));
        double sub = lower * plan.octave1 + second_.step(clean, plan.envelope) * plan.octave2;
        if (plan.drive > 1.0F) {
            const double driven = (std::tanh(sub * plan.drive + plan.bias) - bent) * back;
            dcOut_ = driven - dcIn_ + plan.blockDc * dcOut_;
            dcIn_ = driven;
            sub = dcOut_;
        }
        sub = crossover_[1].step(plan.crossover[1], crossover_[0].step(plan.crossover[0], sub));
        dry_ = plan.dry + (dry_ - plan.dry) * plan.glide;
        wet_ = plan.wet + (wet_ - plan.wet) * plan.glide;
        lfe_ = plan.lfe + (lfe_ - plan.lfe) * plan.glide;
        for (int channel = 0; channel < bus.channels; ++channel) {
            float& sample = bus.channel(channel)[frame];
            sample = sample * dry_ + (channel < 2 ? static_cast<float>(sub) * wet_ : 0.0F);
        }
        lfe[frame] = static_cast<float>(sub) * lfe_;
    }
    lowEdge_.settle();
    for (auto* states : {&highEdge_, &between_, &crossover_}) {
        for (BiquadState& state : *states) {
            state.settle();
        }
    }
    first_.envelope = first_.envelope < 1e-12 ? 0.0 : first_.envelope;
    second_.envelope = second_.envelope < 1e-12 ? 0.0 : second_.envelope;
    dcOut_ = std::abs(dcOut_) < 1e-15 ? 0.0 : dcOut_;
}
