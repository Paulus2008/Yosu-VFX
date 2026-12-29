#include "AudioTap.h"

#include <algorithm>
#include <cmath>

namespace {

constexpr int Block = 256;
constexpr double MostDrift = 0.002;
constexpr std::int64_t Reserve = 1920; // over what is ahead: a block of the writer, 40 ms
constexpr double Tolerance = 480.0;    // no correction within 10 ms: bit for bit at equal rates
constexpr std::int64_t Jump = 9600;    // 200 ms

} // namespace

void AudioTap::write(const float* samples, int channels, int channelStride, int frameStride, int frames, int sampleRate) noexcept {
    if (AudioTap::channels() == 0) {
        return;
    }
    sampleRate_.store(sampleRate, std::memory_order_relaxed);
    Sample block[Block];
    const int count = std::min(channels, Channels);
    for (int done = 0; done < frames;) {
        const int now = std::min(frames - done, Block);
        for (int frame = 0; frame < now; ++frame) {
            block[frame] = {};
            for (int channel = 0; channel < count; ++channel) {
                block[frame].channels[static_cast<std::size_t>(channel)] =
                    samples[static_cast<std::ptrdiff_t>(channel) * channelStride + static_cast<std::ptrdiff_t>(done + frame) * frameStride];
            }
        }
        ring_.write(block, static_cast<std::size_t>(now));
        done += now;
    }
}

float AudioTap::interpolated(std::size_t channel) const noexcept {
    const float b = window_[1].channels[channel];
    if (place_ == 0.0) {
        return b;
    }
    // Cubic through the four.
    const float a = window_[0].channels[channel];
    const float c = window_[2].channels[channel];
    const float d = window_[3].channels[channel];
    const auto t = static_cast<float>(place_);
    return b + 0.5F * t * (c - a + t * (2.0F * a - 5.0F * b + 4.0F * c - d + t * (3.0F * (b - c) + d - a)));
}

int AudioTap::read(std::int32_t* target, int frames) noexcept {
    const int channels = AudioTap::channels();
    std::fill_n(target, static_cast<std::size_t>(channels) * static_cast<std::size_t>(frames), 0);
    const std::int64_t wanted = std::clamp<std::int64_t>(ahead_.load(std::memory_order_relaxed), 0, static_cast<std::int64_t>(ring_.capacity()) - 2 * Jump) + Reserve;
    const auto there = static_cast<std::int64_t>(ring_.size());
    if (!playing_ && there < wanted) {
        return 0; // until enough is there
    }
    if (!playing_ || there - wanted > Jump) {
        ring_.skip(static_cast<std::size_t>(std::max<std::int64_t>(0, there - wanted)));
        distance_ = 0.0;
    } else {
        // The writer comes in blocks and the clock now and then: the mean of a second.
        distance_ += (static_cast<double>(there - wanted) - distance_) * frames / OutputRate;
    }
    double step = static_cast<double>(sampleRate_.load(std::memory_order_relaxed)) / OutputRate;
    if (std::abs(distance_) > Tolerance) {
        step *= 1.0 + std::clamp(distance_ / OutputRate, -MostDrift, MostDrift);
    } else if (step == 1.0) {
        place_ = 0.0;
    }
    playing_ = true;
    const auto count = static_cast<std::size_t>(std::min(channels, Channels));
    for (int frame = 0; frame < frames; ++frame) {
        for (place_ += step; place_ >= 1.0; place_ -= 1.0) {
            std::move(window_.begin() + 1, window_.end(), window_.begin());
            if (!ring_.pop(&window_[3])) {
                playing_ = false; // the mix stands still: silence, and it gathers again
                window_ = {};
                place_ = 0.0;
                return frame;
            }
        }
        for (std::size_t channel = 0; channel < count; ++channel) {
            const double value = std::clamp(static_cast<double>(interpolated(channel)), -1.0, 1.0) * 2147483647.0;
            target[static_cast<std::size_t>(frame) * static_cast<std::size_t>(channels) + channel] = static_cast<std::int32_t>(std::lround(value));
        }
    }
    return frames;
}
