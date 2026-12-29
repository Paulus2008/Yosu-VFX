#pragma once

#include "backend/Audio/Mix/AudioMixdown.h"
#include "backend/Concurrency/SpscRing.h"

#include <array>
#include <cstdint>
#include <vector>

// The envelope of what single tracks put on the speakers, measured in the mix
// while it plays: one LaneBin for every BinFrames of the timeline. The audio
// thread writes them to a ring, the timeline draws them. A full ring loses
// bins, never time.
struct LaneBin {
    static constexpr int Frames = 512;
    static constexpr float Range = 2.0F; // +6 dBFS; full scale of the integers

    std::int64_t bin = 0; // timeline sample / Frames
    int trackId = -1;
    int channels = 0;
    std::array<std::int16_t, MaxSpeakers> low{};
    std::array<std::int16_t, MaxSpeakers> high{};

    static std::int16_t pack(float value) noexcept;
    static float unpack(std::int16_t value) noexcept { return static_cast<float>(value) * Range / 32767.0F; }
};

class LaneEnvelopes final : public TrackBusTap {
public:
    static constexpr int MaximumTracks = 32; // at once

    // Audio thread: the tracks of the plan that is mixed next, and for each the
    // place of its bin (-1: not watched). `shown`: the layout of the project;
    // Stereo also shows a plan in another layout, as its downmix.
    void begin(const AudioMixPlan& plan, const std::vector<std::int8_t>& places, SpeakerLayout shown) noexcept {
        shown_ = shown;
        plan_ = &plan;
        places_ = &places;
    }
    void take(std::size_t track, const AudioBusView& bus, qint64 timelineSample, int frames) noexcept override;

    // Reader thread.
    bool pop(LaneBin* bin) noexcept { return ring_.pop(bin); }

private:
    struct Open {
        LaneBin bin;
        std::array<float, MaxSpeakers> low{};
        std::array<float, MaxSpeakers> high{};
        bool used = false;
    };
    void close(Open& open) noexcept;

    const AudioMixPlan* plan_ = nullptr;
    SpeakerLayout shown_ = SpeakerLayout::Stereo;
    const std::vector<std::int8_t>* places_ = nullptr;
    std::array<Open, MaximumTracks> open_{};
    SpscRing<LaneBin> ring_{4096}; // more than a second of all tracks
};
