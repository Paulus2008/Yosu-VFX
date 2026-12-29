#include "ChannelStrip.h"

#include <algorithm>

StripPlan StripPlan::of(const StripSettings& settings, int sampleRate) noexcept {
    return {GatePlan::of(settings.gate, sampleRate), EqCurve::of(settings.eq, sampleRate),
            CompressorPlan::of(settings.compressor, sampleRate), SubPlan::of(settings.sub, sampleRate)};
}

void ChannelStrip::reset(const StripPlan& plan) noexcept {
    gate_.reset(plan.gate);
    eq_.reset(plan.eq);
    compressor_.reset(plan.compressor);
    sub_.reset(plan.sub);
    quiet_ = TailFrames;
}

bool ChannelStrip::begin(const StripPlan& plan, std::int64_t sample, int frames) noexcept {
    if (sample != next_) {
        reset(plan);
    }
    next_ = sample + frames;
    return !(plan.isOff() && eq_.isFlat() && gate_.isIdle(plan.gate) && compressor_.isIdle(plan.compressor) &&
             sub_.isIdle(plan.sub));
}

void ChannelStrip::setSource(const StripPlan& plan, const SourceChannels& source) noexcept {
    if (!(source == source_)) {
        source_ = source;
        reset(plan);
    }
}

ChannelStrip::Reduction ChannelStrip::process(const StripPlan& plan, const AudioBusView& bus, int frames, bool sounding,
                                              float* lfe) noexcept {
    std::fill_n(lfe, frames, 0.0F);
    quiet_ = sounding ? 0 : std::min(TailFrames, quiet_ + frames);
    if (quiet_ >= TailFrames) {
        reset(plan);
        return {};
    }
    Reduction result;
    if (!gate_.isIdle(plan.gate)) {
        result.gate = gate_.process(plan.gate, bus, frames);
    }
    if (!(plan.eq.isFlat() && eq_.isFlat())) {
        eq_.process(plan.eq, bus, frames);
    }
    if (!compressor_.isIdle(plan.compressor)) {
        result.compressor = compressor_.process(plan.compressor, bus, frames);
    }
    if (!sub_.isIdle(plan.sub)) {
        sub_.process(plan.sub, bus, frames, lfe);
    }
    return result;
}
