#include "LaneEnvelopes.h"

#include <algorithm>
#include <cmath>

std::int16_t LaneBin::pack(float value) noexcept {
    return static_cast<std::int16_t>(std::lround(std::clamp(value / Range, -1.0F, 1.0F) * 32767.0F));
}

void LaneEnvelopes::close(Open& open) noexcept {
    if (open.used) {
        for (std::size_t channel = 0; channel < static_cast<std::size_t>(open.bin.channels); ++channel) {
            open.bin.low[channel] = LaneBin::pack(open.low[channel]);
            open.bin.high[channel] = LaneBin::pack(open.high[channel]);
        }
        ring_.push(open.bin);
        open.used = false;
    }
}

void LaneEnvelopes::take(std::size_t track, const AudioBusView& bus, qint64 timelineSample, int frames) noexcept {
    const int place = (*places_)[track];
    if (place < 0) {
        return;
    }
    Open& open = open_[static_cast<std::size_t>(place)];
    const int trackId = plan_->tracks[track].trackId;
    const int channels = speakerCount(shown_);
    const bool folded = shown_ != plan_->layout;
    const SpeakerLayoutInfo& info = speakerLayoutInfo(plan_->layout);
    const auto downmix = [&](std::size_t side, int frame) {
        float sum = 0.0F;
        for (int channel = 0; channel < bus.channels; ++channel) {
            sum += bus.channel(channel)[frame] * info.speakers[static_cast<std::size_t>(channel)].downmix[side];
        }
        return sum;
    };
    for (int done = 0; done < frames;) {
        const std::int64_t sample = timelineSample + done;
        const std::int64_t bin = sample / LaneBin::Frames;
        const int count = std::min(frames - done, static_cast<int>((bin + 1) * LaneBin::Frames - sample));
        if (!open.used || open.bin.bin != bin || open.bin.trackId != trackId || open.bin.channels != channels) {
            close(open);
            open.bin.bin = bin;
            open.bin.trackId = trackId;
            open.bin.channels = channels;
            open.low.fill(0.0F);
            open.high.fill(0.0F);
            open.used = true;
        }
        for (int channel = 0; channel < channels; ++channel) {
            const float* const samples = bus.channel(channel) + done;
            float low = open.low[static_cast<std::size_t>(channel)];
            float high = open.high[static_cast<std::size_t>(channel)];
            for (int frame = 0; frame < count; ++frame) {
                const float value = folded ? downmix(static_cast<std::size_t>(channel), done + frame) : samples[frame];
                low = std::min(low, value);
                high = std::max(high, value);
            }
            open.low[static_cast<std::size_t>(channel)] = low;
            open.high[static_cast<std::size_t>(channel)] = high;
        }
        done += count;
        if ((sample + count) % LaneBin::Frames == 0) {
            close(open);
        }
    }
}
