#pragma once

#include "backend/Concurrency/SpscRing.h"

#include <array>
#include <atomic>
#include <cstdint>

// The finished mix on its way to a video output. The audio thread writes, the
// thread of the output device reads; neither waits.
//
// The mix is written ahead of what is heard, by as much as the audio device has
// queued (setAhead). The reader stays that far behind it, so that the sound goes
// out with the picture; a small drift of the two clocks is taken up by playing up
// to 0.2 % faster or slower, a larger distance by one jump.
class AudioTap final {
public:
    static constexpr int Channels = 8;
    static constexpr int OutputRate = 48000;
    struct Sample {
        std::array<float, Channels> channels{};
    };

    // What the output takes: 2, the stereo mix, 8, the channels of the bus as they
    // are, or 0 for none: then nothing is written.
    void setChannels(int channels) noexcept { channels_.store(channels, std::memory_order_relaxed); }
    int channels() const noexcept { return channels_.load(std::memory_order_relaxed); }

    // Audio thread. Channel c of frame f lies at samples[c * channelStride + f * frameStride].
    void write(const float* samples, int channels, int channelStride, int frameStride, int frames, int sampleRate) noexcept;
    // The writer's clock: frames that are written and not heard yet. Any thread.
    void setAhead(std::int64_t frames) noexcept { ahead_.store(frames, std::memory_order_relaxed); }

    // Reader: `frames` of channels() at OutputRate, interleaved, full scale 2^31. What
    // is not there is silence. Returns how many were there.
    int read(std::int32_t* target, int frames) noexcept;

private:
    float interpolated(std::size_t channel) const noexcept;

    SpscRing<Sample> ring_{1 << 15};
    std::atomic<int> channels_{0};
    std::atomic<int> sampleRate_{OutputRate};
    std::atomic<std::int64_t> ahead_{0};
    // Reader: the four samples around the place it is at, between [1] and [2].
    std::array<Sample, 4> window_{};
    double place_ = 0.0;
    double distance_ = 0.0; // to where it should be, smoothed
    bool playing_ = false;
};
