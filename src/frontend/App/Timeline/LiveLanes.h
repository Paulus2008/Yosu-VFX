#pragma once

#include "backend/Audio/Meter/LaneEnvelopes.h"

#include <array>
#include <cstdint>
#include <map>
#include <memory>
#include <vector>

// What the open tracks last put on the speakers, for the output rows of the
// timeline: a waveform along the timeline that the playback writes, and a meter
// with peak hold per speaker. Two bytes per speaker and BinFrames samples, in
// blocks that exist where something was played.
class LiveLanes final {
public:
    static constexpr int BinFrames = 2 * LaneBin::Frames;

    struct Extent {
        float low = 0.0F;
        float high = 0.0F;
        bool clipped = false; // over 0 dBFS
        bool measured = false;
    };
    struct Meter {
        float level = 0.0F; // falls evenly
        float hold = 0.0F;  // stays for HoldTicks, then falls too
        int held = 0;
        bool clipped = false; // until clearClip()
    };

    // Bins of another sample rate: what there was does not fit any more.
    void add(const LaneBin& bin, int sampleRate);
    void tick(); // the meters fall; once per picture
    void clear();
    void clearClip(int trackId, int channel);

    int sampleRate() const noexcept { return sampleRate_; }
    // Timeline samples [from, to).
    Extent between(int trackId, int channel, std::int64_t from, std::int64_t to) const noexcept;
    Meter meter(int trackId, int channel) const noexcept;

private:
    static constexpr int BlockBins = 256;
    static constexpr int FullScale = 100; // of the stored bytes; above it: clipped
    static constexpr int HoldTicks = 45;

    struct Value {
        std::int8_t low = 0;
        std::int8_t high = 0;
    };
    struct Block {
        std::array<bool, BlockBins> measured{};
        std::array<std::array<Value, MaxSpeakers>, BlockBins> bins{};
    };
    struct Track {
        std::vector<std::unique_ptr<Block>> blocks;
        std::int64_t last = -1; // bin written last: the next part joins it
        std::array<Meter, MaxSpeakers> meters{};
    };
    static std::int8_t pack(float value) noexcept;

    int sampleRate_ = 0;
    std::map<int, Track> tracks_;
};
