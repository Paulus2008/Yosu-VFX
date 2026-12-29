#include "BinauralRenderer.h"

#include "backend/Audio/Dsp/Fft.h"

#include <algorithm>

namespace {

constexpr int Block = BinauralFilters::BlockFrames;
constexpr int Bins = BinauralFilters::Bins;
using Transform = Fft<Bins>;
using Spectrum = Transform::Spectrum; // real parts, then imaginary

} // namespace

BinauralFilters::BinauralFilters(const SpeakerResponses& responses)
    : layout_(responses.layout), sampleRate_(responses.sampleRate) {
    const int channels = speakerCount(layout_);
    const int frames = std::min(responses.frames, MaximumFrames);
    partitions_ = std::max(1, (frames + Block - 1) / Block);
    spectra_.resize(static_cast<std::size_t>(channels) * static_cast<std::size_t>(partitions_) *
                    2 * Bins);
    Spectrum work;
    for (int channel = 0; channel < channels; ++channel) {
        for (int partition = 0; partition < partitions_; ++partition) {
            Spectrum spectrum{};
            const int first = partition * Block;
            for (int frame = 0; frame < std::min(Block, frames - first); ++frame) {
                // A cut response fades out over its last block.
                const float fade = responses.frames > MaximumFrames && partition == partitions_ - 1
                    ? 1.0F - static_cast<float>(frame + 1) / Block : 1.0F;
                const auto at = static_cast<std::size_t>(frame);
                spectrum[at] = responses.ear(channel, 0)[first + frame] * fade / Bins;
                spectrum[at + Bins] = responses.ear(channel, 1)[first + frame] * fade / Bins;
            }
            Transform::forward(spectrum, work);
            std::copy(spectrum.begin(), spectrum.end(),
                      spectra_.begin() +
                          static_cast<std::ptrdiff_t>(channel * partitions_ + partition) * 2 * Bins);
        }
    }
}

struct BinauralRenderer::Lines {
    struct Channel {
        std::array<float, 2 * Block> input{}; // the last block, then the open one
        std::array<Spectrum, BinauralFilters::MaximumPartitions> spectra{};
        // Silent blocks in a row; a line that has run empty costs nothing.
        int quietBlocks = BinauralFilters::MaximumPartitions + 1;
    };
    std::array<Channel, MaxSpeakers> channels;
    std::array<float, 2 * Block> output{}; // stereo, played while a block fills
    int fill = 0;
    int newest = 0; // slot of the newest spectrum
};

BinauralRenderer::BinauralRenderer() : lines_(std::make_unique<Lines>()) {}

BinauralRenderer::~BinauralRenderer() = default;

void BinauralRenderer::reset() noexcept {
    // The spectra behind an empty line are never read, so they may stay.
    for (Lines::Channel& channel : lines_->channels) {
        channel.input.fill(0.0F);
        if (channel.quietBlocks <= BinauralFilters::MaximumPartitions) {
            for (Spectrum& spectrum : channel.spectra) {
                spectrum.fill(0.0F);
            }
            channel.quietBlocks = BinauralFilters::MaximumPartitions + 1;
        }
    }
    lines_->output.fill(0.0F);
    lines_->fill = 0;
}

void BinauralRenderer::process(const BinauralFilters& filters, const AudioBusView& bus, int frames,
                               float* stereo) noexcept {
    Lines& lines = *lines_;
    for (int done = 0; done < frames;) {
        const int count = std::min(frames - done, Block - lines.fill);
        for (int channel = 0; channel < bus.channels; ++channel) {
            std::copy_n(bus.channel(channel) + done, count,
                        lines.channels[static_cast<std::size_t>(channel)].input.data() + Block +
                            lines.fill);
        }
        std::copy_n(lines.output.data() + lines.fill * 2, count * 2, stereo + done * 2);
        lines.fill += count;
        done += count;
        if (lines.fill == Block) {
            transformBlock(filters, bus.channels);
            lines.fill = 0;
        }
    }
}

void BinauralRenderer::transformBlock(const BinauralFilters& filters, int channels) noexcept {
    Lines& lines = *lines_;
    constexpr int Slots = BinauralFilters::MaximumPartitions;
    lines.newest = (lines.newest + 1) % Slots;
    Spectrum sum{};
    Spectrum work;
    bool sounds = false;
    for (int index = 0; index < channels; ++index) {
        Lines::Channel& channel = lines.channels[static_cast<std::size_t>(index)];
        const bool quiet = std::all_of(channel.input.begin() + Block, channel.input.end(),
                                       [](float value) { return value == 0.0F; });
        channel.quietBlocks = quiet ? std::min(channel.quietBlocks + 1, Slots + 1) : 0;
        Spectrum& newest = channel.spectra[static_cast<std::size_t>(lines.newest)];
        // One silent block more than the window: the previous one is in it.
        if (channel.quietBlocks > 1) {
            if (channel.quietBlocks <= Slots) {
                newest.fill(0.0F);
            }
        } else {
            std::copy(channel.input.begin(), channel.input.end(), newest.begin());
            std::fill(newest.begin() + Bins, newest.end(), 0.0F);
            Transform::forward(newest, work);
        }
        std::copy(channel.input.begin() + Block, channel.input.end(), channel.input.begin());
        if (channel.quietBlocks > filters.partitions_) {
            continue;
        }
        sounds = true;
        for (int partition = 0; partition < filters.partitions_; ++partition) {
            const Spectrum& input = channel.spectra[static_cast<std::size_t>(
                (lines.newest - partition + Slots) % Slots)];
            const float* const xr = input.data();
            const float* const xi = xr + Bins;
            const float* const hr = filters.spectrum(index, partition);
            const float* const hi = hr + Bins;
            float* const yr = sum.data();
            float* const yi = yr + Bins;
            for (int bin = 0; bin < Bins; ++bin) {
                yr[bin] += xr[bin] * hr[bin] - xi[bin] * hi[bin];
                yi[bin] += xr[bin] * hi[bin] + xi[bin] * hr[bin];
            }
        }
    }
    if (!sounds) {
        lines.output.fill(0.0F);
        return;
    }
    // The second half of the result is free of wrap-around (overlap-save).
    Transform::inverse(sum, work);
    for (int frame = 0; frame < Block; ++frame) {
        const auto at = static_cast<std::size_t>(frame);
        lines.output[at * 2] = sum[at + Block];
        lines.output[at * 2 + 1] = sum[at + Block + Bins];
    }
}
