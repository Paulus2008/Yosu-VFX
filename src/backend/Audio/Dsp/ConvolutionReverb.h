#pragma once

#include "Fft.h"
#include "RoomResponse.h"

#include <memory>
#include <vector>

// Convolution of a mono signal with a RoomResponse, onto the speakers of a bus.
// The first 2048 frames of the response run in blocks of 64 (a transform of
// 128 points), the rest in blocks of 1024 whose work is spread over the 15
// small blocks after them: a long room costs the audio thread the same in
// every callback. The result is Latency frames late and exact otherwise.
// Two speakers share a transform (real and imaginary part).

// The response as spectra. Built away from the audio thread, then immutable.
class RoomFilters final {
public:
    static constexpr int Block = 64;
    static constexpr int TailBlock = 1024;
    static constexpr int HeadParts = 2 * TailBlock / Block;
    // Of the longest room there is.
    static constexpr int tailPartsFor(int sampleRate) noexcept {
        constexpr float Longest = RoomSettings::MaximumDecay + RoomSettings::MaximumPreDelayMs / 1000.0F;
        return static_cast<int>(Longest * static_cast<float>(sampleRate)) / TailBlock + 1;
    }
    static constexpr int MaximumPairs = (MaxSpeakers + 1) / 2;

    explicit RoomFilters(const RoomResponse& response);

    SpeakerLayout layout() const noexcept { return layout_; }
    int sampleRate() const noexcept { return sampleRate_; }

private:
    friend class ConvolutionReverb;
    using Head = Fft<2 * Block>;
    using Tail = Fft<2 * TailBlock>;

    int pairs() const noexcept { return (static_cast<int>(speakers_.size()) + 1) / 2; }

    SpeakerLayout layout_;
    int sampleRate_;
    std::vector<int> speakers_;       // bus channels, two of them a pair
    std::vector<Head::Spectrum> head_; // [pair][part]
    std::vector<Tail::Spectrum> tail_; // [pair][part]
    int tailParts_ = 0;
};

// Runs on the audio thread: no allocation after the constructor.
class ConvolutionReverb final {
public:
    static constexpr int Latency = RoomFilters::Block;

    explicit ConvolutionReverb(int sampleRate); // with room for every response
    ~ConvolutionReverb();

    void reset() noexcept;
    // Adds the room to `bus` (filters.layout()). Other filters than in the last
    // call take over without a click. `input` null: silence.
    void process(const RoomFilters& filters, const float* input, int frames, const AudioBusView& bus) noexcept;
    // Nothing sounds any more.
    bool isSilent() const noexcept;

private:
    struct Lines;
    void step(const RoomFilters& filters) noexcept;
    void workOnTail(const RoomFilters& filters, int slice) noexcept;
    std::unique_ptr<Lines> lines_;
};
