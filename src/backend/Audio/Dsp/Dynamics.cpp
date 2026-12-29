#include "Dynamics.h"

#include <algorithm>
#include <cmath>
#include <limits>

namespace {

float linear(float decibels) noexcept {
    return std::pow(10.0F, decibels / 20.0F);
}

// What is left of a distance after one sample, when 1/e is left after `ms`.
float remainder(float ms, int sampleRate) noexcept {
    return std::exp(-1000.0F / (ms * static_cast<float>(sampleRate)));
}

float loudest(const AudioBusView& bus, int frame) noexcept {
    float level = 0.0F;
    for (int channel = 0; channel < bus.channels; ++channel) {
        level = std::max(level, std::abs(bus.channel(channel)[frame]));
    }
    return level;
}

void scale(const AudioBusView& bus, int frame, float gain) noexcept {
    for (int channel = 0; channel < bus.channels; ++channel) {
        bus.channel(channel)[frame] *= gain;
    }
}

} // namespace

GateSettings GateSettings::clamped() const noexcept {
    return {on, std::clamp(thresholdDb, -80.0F, 0.0F), std::clamp(attackMs, 0.1F, 100.0F),
            std::clamp(holdMs, 0.0F, 1000.0F), std::clamp(releaseMs, 10.0F, 2000.0F), std::clamp(rangeDb, -80.0F, 0.0F)};
}

CompressorSettings CompressorSettings::clamped() const noexcept {
    return {on, std::clamp(thresholdDb, -60.0F, 0.0F), std::clamp(ratio, 1.0F, 20.0F), std::clamp(kneeDb, 0.0F, 24.0F),
            std::clamp(attackMs, 0.1F, 100.0F), std::clamp(releaseMs, 10.0F, 1000.0F), autoMakeup};
}

float CompressorSettings::reductionDb(float levelDb) const noexcept {
    const float over = levelDb - thresholdDb;
    const float slope = 1.0F - 1.0F / ratio;
    if (2.0F * over <= -kneeDb) {
        return 0.0F;
    }
    if (2.0F * over < kneeDb) {
        const float inside = over + kneeDb / 2.0F;
        return slope * inside * inside / (2.0F * kneeDb);
    }
    return slope * over;
}

GatePlan GatePlan::of(const GateSettings& settings, int sampleRate) noexcept {
    if (!settings.on) { // always open
        return {false, 0.0F, 0.0F, 1.0F, remainder(5.0F, sampleRate), remainder(5.0F, sampleRate), 0};
    }
    return {settings.on,
            linear(settings.thresholdDb),
            linear(settings.thresholdDb - 4.0F),
            linear(settings.rangeDb),
            remainder(settings.attackMs, sampleRate),
            remainder(settings.releaseMs, sampleRate),
            static_cast<int>(settings.holdMs * static_cast<float>(sampleRate) / 1000.0F)};
}

CompressorPlan CompressorPlan::of(const CompressorSettings& settings, int sampleRate) noexcept {
    return {settings,
            settings.on ? linear(settings.thresholdDb - settings.kneeDb / 2.0F) : std::numeric_limits<float>::max(),
            remainder(settings.attackMs, sampleRate),
            remainder(settings.releaseMs, sampleRate),
            settings.on ? linear(settings.makeupDb()) : 1.0F,
            remainder(5.0F, sampleRate)};
}

float NoiseGate::process(const GatePlan& plan, const AudioBusView& bus, int frames) noexcept {
    float smallest = 1.0F;
    for (int frame = 0; frame < frames; ++frame) {
        const float level = loudest(bus, frame);
        if (level >= (open_ ? plan.close : plan.open)) {
            open_ = true;
            // Never less than half a period of 25 Hz: the gate follows the
            // sound, not the wave.
            held_ = std::max(plan.holdFrames, 960);
        } else if (held_ > 0) {
            --held_;
        } else {
            open_ = false;
        }
        const float goal = open_ ? 1.0F : plan.floor;
        gain_ = goal + (gain_ - goal) * (open_ ? plan.attack : plan.release);
        smallest = std::min(smallest, gain_);
        scale(bus, frame, gain_);
    }
    return smallest;
}

float Compressor::process(const CompressorPlan& plan, const AudioBusView& bus, int frames) noexcept {
    constexpr float Settled = 1e-4F; // dB
    float most = 0.0F;
    for (int frame = 0; frame < frames; ++frame) {
        makeup_ = plan.makeup + (makeup_ - plan.makeup) * plan.glide;
        const float level = loudest(bus, frame);
        const float wanted = level > plan.quiet ? plan.settings.reductionDb(20.0F * std::log10(level)) : 0.0F;
        peakDb_ = std::max(wanted, peakDb_ * plan.release);
        reductionDb_ = peakDb_ + (reductionDb_ - peakDb_) * plan.attack;
        if (peakDb_ < Settled && reductionDb_ < Settled) {
            peakDb_ = 0.0F;
            reductionDb_ = 0.0F;
            scale(bus, frame, makeup_);
            continue;
        }
        most = std::max(most, reductionDb_);
        scale(bus, frame, makeup_ * linear(-reductionDb_));
    }
    return linear(-most);
}
