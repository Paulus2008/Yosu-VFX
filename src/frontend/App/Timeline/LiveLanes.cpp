#include "LiveLanes.h"

#include <algorithm>
#include <cmath>

namespace {

constexpr float Fall = 0.86F;
constexpr float Silence = 0.001F;
// Rounding of the way here (LaneBin) must not make a clip of full scale.
constexpr float ClipLevel = 1.0002F;

} // namespace

std::int8_t LiveLanes::pack(float value) noexcept {
    const float size = std::abs(value);
    const int stored = size > ClipLevel ? std::clamp(static_cast<int>(std::lround(size * FullScale)), FullScale + 1, 127)
                                        : std::min(static_cast<int>(std::lround(size * FullScale)), FullScale);
    return static_cast<std::int8_t>(value < 0.0F ? -stored : stored);
}

void LiveLanes::add(const LaneBin& bin, int sampleRate) {
    if (sampleRate != sampleRate_) {
        tracks_.clear();
        sampleRate_ = sampleRate;
    }
    if (bin.bin < 0) {
        return;
    }
    Track& track = tracks_[bin.trackId];
    const std::int64_t place = bin.bin * LaneBin::Frames / BinFrames;
    const auto block = static_cast<std::size_t>(place / BlockBins);
    if (block >= track.blocks.size()) {
        track.blocks.resize(block + 1);
    }
    if (!track.blocks[block]) {
        track.blocks[block] = std::make_unique<Block>();
    }
    const auto inBlock = static_cast<std::size_t>(place % BlockBins);
    auto& values = track.blocks[block]->bins[inBlock];
    if (track.last != place) { // played again: only the new sound counts
        values = {};
        track.last = place;
        track.blocks[block]->measured[inBlock] = true;
    }
    for (std::size_t channel = 0; channel < static_cast<std::size_t>(bin.channels); ++channel) {
        const float low = LaneBin::unpack(bin.low[channel]);
        const float high = LaneBin::unpack(bin.high[channel]);
        values[channel].low = std::min(values[channel].low, pack(low));
        values[channel].high = std::max(values[channel].high, pack(high));
        Meter& meter = track.meters[channel];
        const float peak = std::max(-low, high);
        meter.level = std::max(meter.level, peak);
        if (peak >= meter.hold) {
            meter.hold = peak;
            meter.held = HoldTicks;
        }
        meter.clipped = meter.clipped || peak > ClipLevel;
    }
}

void LiveLanes::tick() {
    for (auto& [id, track] : tracks_) {
        for (Meter& meter : track.meters) {
            meter.level = meter.level * Fall < Silence ? 0.0F : meter.level * Fall;
            if (meter.held > 0) {
                --meter.held;
            } else {
                meter.hold = meter.hold * Fall < Silence ? 0.0F : meter.hold * Fall;
            }
        }
    }
}

void LiveLanes::clear() { tracks_.clear(); }

void LiveLanes::clearClip(int trackId, int channel) {
    if (const auto found = tracks_.find(trackId); found != tracks_.end()) {
        found->second.meters[static_cast<std::size_t>(channel)].clipped = false;
    }
}

LiveLanes::Extent LiveLanes::between(int trackId, int channel, std::int64_t from, std::int64_t to) const noexcept {
    Extent extent;
    const auto found = tracks_.find(trackId);
    if (found == tracks_.end() || to <= from || to <= 0) {
        return extent;
    }
    const auto& blocks = found->second.blocks;
    const std::int64_t last = std::min((to - 1) / BinFrames, static_cast<std::int64_t>(blocks.size()) * BlockBins - 1);
    int low = 0;
    int high = 0;
    for (std::int64_t place = std::max<std::int64_t>(0, from) / BinFrames; place <= last; ++place) {
        const Block* const block = blocks[static_cast<std::size_t>(place / BlockBins)].get();
        if (!block) {
            place = (place / BlockBins + 1) * BlockBins - 1;
            continue;
        }
        const auto inBlock = static_cast<std::size_t>(place % BlockBins);
        extent.measured = extent.measured || block->measured[inBlock];
        const Value& value = block->bins[inBlock][static_cast<std::size_t>(channel)];
        low = std::min<int>(low, value.low);
        high = std::max<int>(high, value.high);
    }
    extent.low = static_cast<float>(low) / FullScale;
    extent.high = static_cast<float>(high) / FullScale;
    extent.clipped = low < -FullScale || high > FullScale;
    return extent;
}

LiveLanes::Meter LiveLanes::meter(int trackId, int channel) const noexcept {
    const auto found = tracks_.find(trackId);
    return found == tracks_.end() ? Meter{} : found->second.meters[static_cast<std::size_t>(channel)];
}
