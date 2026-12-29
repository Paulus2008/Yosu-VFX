#include "ConvolutionReverb.h"

#include <algorithm>
#include <array>
#include <cmath>

namespace {

constexpr int Block = RoomFilters::Block;
constexpr int TailBlock = RoomFilters::TailBlock;
constexpr int Slices = TailBlock / Block;
// Of a new room: the old one is gone after half of it, and so are the blocks
// of the tail that were begun with the old response; then the new one rises.
constexpr int FadeFrames = 4 * TailBlock;

template <typename Spectrum>
void multiplyAdd(const Spectrum& x, const Spectrum& h, Spectrum& y) noexcept {
    constexpr std::size_t Bins = std::tuple_size_v<Spectrum> / 2;
    const float* const xr = x.data();
    const float* const xi = xr + Bins;
    const float* const hr = h.data();
    const float* const hi = hr + Bins;
    float* const yr = y.data();
    float* const yi = yr + Bins;
    for (std::size_t bin = 0; bin < Bins; ++bin) {
        yr[bin] += xr[bin] * hr[bin] - xi[bin] * hi[bin];
        yi[bin] += xr[bin] * hi[bin] + xi[bin] * hr[bin];
    }
}

// One part of the response of a pair of speakers.
template <typename Transform, int Size>
typename Transform::Spectrum spectrumOf(const float* real, const float* imaginary, int frames) {
    typename Transform::Spectrum spectrum{};
    typename Transform::Spectrum work;
    for (int frame = 0; frame < std::min(Size, frames); ++frame) {
        spectrum[static_cast<std::size_t>(frame)] = real[frame] / (2 * Size);
        spectrum[static_cast<std::size_t>(frame + 2 * Size)] = imaginary ? imaginary[frame] / (2 * Size) : 0.0F;
    }
    Transform::forward(spectrum, work);
    return spectrum;
}

} // namespace

RoomFilters::RoomFilters(const RoomResponse& response)
    : layout_(response.layout), sampleRate_(response.sampleRate), speakers_(response.speakers) {
    const int frames = response.frames;
    constexpr int HeadFrames = HeadParts * Block;
    tailParts_ = std::clamp((frames - HeadFrames + TailBlock - 1) / TailBlock, 0, tailPartsFor(sampleRate_));
    for (int pair = 0; pair < pairs(); ++pair) {
        const float* const real = response.run(pair * 2);
        const float* const imaginary =
            pair * 2 + 1 < static_cast<int>(speakers_.size()) ? response.run(pair * 2 + 1) : nullptr;
        const auto from = [imaginary](int first) { return imaginary ? imaginary + first : nullptr; };
        for (int part = 0; part < HeadParts; ++part) {
            const int first = std::min(part * Block, frames);
            head_.push_back(spectrumOf<Head, Block>(real + first, from(first), frames - first));
        }
        for (int part = 0; part < tailParts_; ++part) {
            const int first = HeadFrames + part * TailBlock;
            tail_.push_back(spectrumOf<Tail, TailBlock>(real + first, from(first), frames - first));
        }
    }
}

struct ConvolutionReverb::Lines {
    using Head = RoomFilters::Head;
    using Tail = RoomFilters::Tail;
    template <int Frames>
    using Pairs = std::array<std::array<float, static_cast<std::size_t>(2 * Frames)>, RoomFilters::MaximumPairs>;

    std::array<float, 2 * Block> input{}; // the last block, then the open one
    std::array<Head::Spectrum, RoomFilters::HeadParts> head{};
    std::array<float, 2 * TailBlock> tailInput{};
    std::vector<Tail::Spectrum> tail; // a ring, newest at tailNewest
    Tail::Spectrum sum{};             // of the pair that is worked on
    Tail::Spectrum work{};
    Pairs<TailBlock> ready{};   // per pair: real run, imaginary run
    Pairs<TailBlock> playing{};
    Pairs<Block> output{};      // played while a block fills
    int fill = 0;
    int slice = 0; // small blocks since the tail got its last one
    int headNewest = 0;
    int tailNewest = 0;
    int quietBlocks = QuietForEver;
    // Another room: the last sample of the old one fades, the new one rises.
    const RoomFilters* heard = nullptr; // compared only
    int faded = FadeFrames;
    std::array<float, MaxSpeakers> last{};
    std::array<float, MaxSpeakers> rest{};

    static constexpr int QuietForEver = 1 << 28;
    int longest() const noexcept { return RoomFilters::HeadParts + (static_cast<int>(tail.size()) + 3) * Slices; }
};

ConvolutionReverb::ConvolutionReverb(int sampleRate) : lines_(std::make_unique<Lines>()) {
    lines_->tail.resize(static_cast<std::size_t>(RoomFilters::tailPartsFor(sampleRate)));
}

ConvolutionReverb::~ConvolutionReverb() = default;

bool ConvolutionReverb::isSilent() const noexcept {
    return lines_->quietBlocks > lines_->longest();
}

void ConvolutionReverb::reset() noexcept {
    Lines& lines = *lines_;
    if (!isSilent()) {
        for (Lines::Head::Spectrum& spectrum : lines.head) {
            spectrum.fill(0.0F);
        }
        for (Lines::Tail::Spectrum& spectrum : lines.tail) {
            spectrum.fill(0.0F);
        }
    }
    lines.input.fill(0.0F);
    lines.tailInput.fill(0.0F);
    lines.sum.fill(0.0F);
    lines.ready = {};
    lines.playing = {};
    lines.output = {};
    lines.fill = 0;
    lines.slice = 0;
    lines.quietBlocks = Lines::QuietForEver;
    lines.heard = nullptr;
    lines.faded = FadeFrames;
    lines.last = {};
    lines.rest = {};
}

void ConvolutionReverb::process(const RoomFilters& filters, const float* input, int frames,
                                const AudioBusView& bus) noexcept {
    Lines& lines = *lines_;
    const bool quiet = !input || std::all_of(input, input + frames, [](float value) { return value == 0.0F; });
    if (quiet && isSilent()) {
        lines.heard = &filters;
        return;
    }
    if (lines.heard != &filters) {
        if (lines.heard && !isSilent()) {
            lines.rest = lines.last;
            lines.faded = 0;
        }
        lines.heard = &filters;
    }
    if (isSilent()) {
        lines.quietBlocks = 0;
    }
    for (int done = 0; done < frames;) {
        const int count = std::min(frames - done, Block - lines.fill);
        float* const open = lines.input.data() + Block + lines.fill;
        if (input) {
            std::copy_n(input + done, count, open);
        } else {
            std::fill_n(open, count, 0.0F);
        }
        for (std::size_t index = 0; index < filters.speakers_.size(); ++index) {
            const float* const from = lines.output[index / 2].data() + (index % 2) * Block + lines.fill;
            const int channel = filters.speakers_[index];
            float* const to = bus.channel(channel) + done;
            float& last = lines.last[static_cast<std::size_t>(channel)];
            if (lines.faded >= FadeFrames) {
                for (int frame = 0; frame < count; ++frame) {
                    to[frame] += from[frame];
                }
                last = from[count - 1];
                continue;
            }
            const float rest = lines.rest[static_cast<std::size_t>(channel)];
            for (int frame = 0; frame < count; ++frame) {
                const float place = 2.0F * static_cast<float>(lines.faded + frame) / FadeFrames - 1.0F;
                last = from[frame] * std::clamp(place, 0.0F, 1.0F) + rest * std::max(0.0F, -place);
                to[frame] += last;
            }
        }
        lines.faded = std::min(FadeFrames, lines.faded + count);
        lines.fill += count;
        done += count;
        if (lines.fill == Block) {
            step(filters);
            lines.fill = 0;
        }
    }
}

// A block of 64 is complete: its part of the output, and a slice of the tail.
void ConvolutionReverb::step(const RoomFilters& filters) noexcept {
    Lines& lines = *lines_;
    const bool quiet =
        std::all_of(lines.input.begin() + Block, lines.input.end(), [](float value) { return value == 0.0F; });
    lines.quietBlocks = quiet ? std::min(lines.quietBlocks + 1, Lines::QuietForEver) : 0;
    std::copy_n(lines.input.data() + Block, Block, lines.tailInput.data() + TailBlock + lines.slice * Block);

    lines.headNewest = (lines.headNewest + 1) % RoomFilters::HeadParts;
    Lines::Head::Spectrum work;
    Lines::Head::Spectrum& newest = lines.head[static_cast<std::size_t>(lines.headNewest)];
    newest.fill(0.0F);
    const bool headSounds = lines.quietBlocks <= RoomFilters::HeadParts;
    if (lines.quietBlocks <= 1) {
        std::copy(lines.input.begin(), lines.input.end(), newest.begin());
        Lines::Head::forward(newest, work);
    }
    std::copy_n(lines.input.data() + Block, Block, lines.input.data());

    // The tail of the block before last begins to sound one step after the
    // slice that takes a new one.
    if (lines.slice == 0) {
        lines.playing = lines.ready;
        lines.ready = {};
    }
    for (int pair = 0; pair < filters.pairs(); ++pair) {
        auto& output = lines.output[static_cast<std::size_t>(pair)];
        const float* const tail = lines.playing[static_cast<std::size_t>(pair)].data() + lines.slice * Block;
        std::copy_n(tail, Block, output.data());
        std::copy_n(tail + TailBlock, Block, output.data() + Block);
        if (!headSounds) {
            continue;
        }
        Lines::Head::Spectrum sum{};
        const auto* const parts = filters.head_.data() + static_cast<std::ptrdiff_t>(pair) * RoomFilters::HeadParts;
        for (int part = 0; part < RoomFilters::HeadParts; ++part) {
            const int slot = (lines.headNewest - part + RoomFilters::HeadParts) % RoomFilters::HeadParts;
            multiplyAdd(lines.head[static_cast<std::size_t>(slot)], parts[part], sum);
        }
        Lines::Head::inverse(sum, work);
        for (int frame = 0; frame < Block; ++frame) { // overlap-save: the second half
            output[static_cast<std::size_t>(frame)] += sum[static_cast<std::size_t>(Block + frame)];
            output[static_cast<std::size_t>(Block + frame)] += sum[static_cast<std::size_t>(3 * Block + frame)];
        }
    }
    workOnTail(filters, lines.slice);
    lines.slice = (lines.slice + 1) % Slices;
}

// Slices 0 .. 14 multiply the spectra of the blocks before; the last slice
// completes a block and takes its spectrum.
void ConvolutionReverb::workOnTail(const RoomFilters& filters, int slice) noexcept {
    Lines& lines = *lines_;
    const int places = static_cast<int>(lines.tail.size());
    const int parts = std::min(filters.tailParts_, places);
    if (parts == 0) {
        return;
    }
    if (slice == Slices - 1) {
        lines.tailNewest = (lines.tailNewest + 1) % places;
        Lines::Tail::Spectrum& newest = lines.tail[static_cast<std::size_t>(lines.tailNewest)];
        newest.fill(0.0F);
        if (lines.quietBlocks < 2 * Slices) {
            std::copy(lines.tailInput.begin(), lines.tailInput.end(), newest.begin());
            Lines::Tail::forward(newest, lines.work);
        }
        std::copy_n(lines.tailInput.data() + TailBlock, TailBlock, lines.tailInput.data());
        return;
    }
    const int all = filters.pairs() * parts;
    const int end = all * (slice + 1) / (Slices - 1);
    for (int unit = all * slice / (Slices - 1); unit < end; ++unit) {
        const int pair = unit / parts;
        const int part = unit % parts;
        if (part == 0) {
            lines.sum.fill(0.0F);
        }
        multiplyAdd(lines.tail[static_cast<std::size_t>((lines.tailNewest - part + places) % places)],
                    filters.tail_[static_cast<std::size_t>(unit)], lines.sum);
        if (part == parts - 1) {
            Lines::Tail::inverse(lines.sum, lines.work);
            auto& ready = lines.ready[static_cast<std::size_t>(pair)];
            std::copy_n(lines.sum.data() + TailBlock, TailBlock, ready.data());
            std::copy_n(lines.sum.data() + 3 * TailBlock, TailBlock, ready.data() + TailBlock);
        }
    }
}
