#pragma once

#include "backend/Audio/Spatial/SpeakerLayout.h"

#include <algorithm>
#include <cstddef>
#include <vector>

// Delays the channels of a bus by a fixed number of frames. The memory is
// taken once (constructor); process() allocates nothing.
class BusDelay final {
public:
    BusDelay(int channels, int maximumDelay, int maximumFrames)
        : stride_(static_cast<std::size_t>(maximumDelay + maximumFrames)),
          line_(stride_ * static_cast<std::size_t>(channels)) {}

    void setDelay(int frames) noexcept {
        delay_ = frames;
        reset();
    }
    void reset() noexcept { std::fill(line_.begin(), line_.end(), 0.0F); }

    // In place, times gain[n] at output frame n (null: unchanged).
    void process(const AudioBusView& bus, int frames, const float* gain) noexcept {
        for (int index = 0; index < bus.channels; ++index) {
            float* const line = line_.data() + stride_ * static_cast<std::size_t>(index);
            float* const samples = bus.channel(index);
            std::copy_n(samples, frames, line + delay_);
            if (gain) {
                for (int frame = 0; frame < frames; ++frame) {
                    samples[frame] = line[frame] * gain[frame];
                }
            } else {
                std::copy_n(line, frames, samples);
            }
            std::copy(line + frames, line + frames + delay_, line);
        }
    }

private:
    std::size_t stride_;
    std::vector<float> line_;
    int delay_ = 0;
};
