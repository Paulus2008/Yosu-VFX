#pragma once

#include "SpeakerLayout.h"

#include <array>
#include <memory>
#include <vector>

// Surround on headphones: every speaker of a layout is heard from its
// direction, through the measured responses of a head (SofaFile loads them).
// The convolution is partitioned (Gardner): blocks of BlockFrames in the
// frequency domain, one forward transform per speaker and a single inverse
// one for both ears. The output is BlockFrames late (1.3 ms at 48 kHz).

// The responses at both ears to every speaker of a layout; the LFE, which has
// no direction, reaches both ears alike.
struct SpeakerResponses {
    SpeakerLayout layout = SpeakerLayout::Stereo;
    int sampleRate = 48000;
    int frames = 0;
    std::vector<float> samples; // [channel][ear][frame]

    float* ear(int channel, int side) noexcept {
        return samples.data() + static_cast<std::ptrdiff_t>(channel * 2 + side) * frames;
    }
    const float* ear(int channel, int side) const noexcept {
        return samples.data() + static_cast<std::ptrdiff_t>(channel * 2 + side) * frames;
    }
};

// The responses as spectra. Built away from the audio thread, then immutable.
class BinauralFilters final {
public:
    static constexpr int BlockFrames = 64;
    static constexpr int Bins = 2 * BlockFrames;
    static constexpr int MaximumPartitions = 64;
    // Longer responses (rooms) are cut here.
    static constexpr int MaximumFrames = MaximumPartitions * BlockFrames;

    explicit BinauralFilters(const SpeakerResponses& responses);

    SpeakerLayout layout() const noexcept { return layout_; }
    int sampleRate() const noexcept { return sampleRate_; }

private:
    friend class BinauralRenderer;
    // Bins of one partition, real parts then imaginary parts. The left ear
    // is the real, the right ear the imaginary part in time.
    const float* spectrum(int channel, int partition) const noexcept {
        return spectra_.data() +
               static_cast<std::ptrdiff_t>(channel * partitions_ + partition) * 2 * Bins;
    }

    SpeakerLayout layout_;
    int sampleRate_;
    int partitions_ = 0;
    std::vector<float> spectra_;
};

// Runs on the audio thread, without allocation or lock.
class BinauralRenderer final {
public:
    BinauralRenderer();
    ~BinauralRenderer();

    // Silence in the lines (a jump of the playhead, other filters).
    void reset() noexcept;
    // `bus` in filters.layout() to interleaved stereo (overwritten); any
    // number of frames.
    void process(const BinauralFilters& filters, const AudioBusView& bus, int frames,
                 float* stereo) noexcept;

private:
    struct Lines;
    void transformBlock(const BinauralFilters& filters, int channels) noexcept;
    std::unique_ptr<Lines> lines_;
};
