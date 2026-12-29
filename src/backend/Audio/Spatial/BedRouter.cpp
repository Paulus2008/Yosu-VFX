#include "BedRouter.h"

#include "SpatialPanner.h"

#include <cmath>
#include <optional>
#include <vector>

namespace {

// Speaker positions beyond those of our own layouts (AV_CHAN_* bits).
constexpr int BackLeft = 4;
constexpr int BackRight = 5;
constexpr int BackCentre = 8;
constexpr int SideLeft = 9;
constexpr int SideRight = 10;
constexpr int LowFrequency = 3;
constexpr int LowFrequency2 = 35;
constexpr float Minus3dB = 0.70710678F;

struct Direction {
    int bit;
    float azimuth;
    float elevation;
};

constexpr Direction Directions[] = {
    {0, -30.0F, 0.0F},   {1, 30.0F, 0.0F},    {2, 0.0F, 0.0F},
    {BackLeft, -140.0F, 0.0F}, {BackRight, 140.0F, 0.0F},
    {6, -15.0F, 0.0F},   {7, 15.0F, 0.0F},    {BackCentre, 180.0F, 0.0F},
    {SideLeft, -90.0F, 0.0F}, {SideRight, 90.0F, 0.0F},
    {11, 0.0F, 90.0F},   {12, -45.0F, 45.0F}, {13, 0.0F, 45.0F},   {14, 45.0F, 45.0F},
    {15, -135.0F, 45.0F}, {16, 180.0F, 45.0F}, {17, 135.0F, 45.0F},
    {31, -60.0F, 0.0F},  {32, 60.0F, 0.0F},   {33, -110.0F, 0.0F}, {34, 110.0F, 0.0F},
    {36, -90.0F, 45.0F}, {37, 90.0F, 45.0F}};

SpatialPosition positionOf(const Direction& direction) {
    constexpr float Radians = 3.14159265F / 180.0F;
    const float level = std::cos(direction.elevation * Radians);
    return {std::sin(direction.azimuth * Radians) * level,
            std::cos(direction.azimuth * Radians) * level,
            std::sin(direction.elevation * Radians), 0.0F};
}

std::optional<std::size_t> channelOf(const SpeakerLayoutInfo& info, int maskBit) {
    for (std::size_t index = 0; index < static_cast<std::size_t>(info.channels); ++index) {
        if (info.speakers[index].maskBit == maskBit) {
            return index;
        }
    }
    return std::nullopt;
}

} // namespace

const BedRouter& BedRouter::forLayout(SpeakerLayout layout) {
    return tableForLayout<BedRouter>(layout);
}

BedRouter::BedRouter(SpeakerLayout layout) : layout_(layout) {
    const SpeakerLayoutInfo& info = speakerLayoutInfo(layout);
    const auto at = [this](int bit) -> auto& { return gains_[static_cast<std::size_t>(bit)]; };
    if (const auto lfe = channelOf(info, LowFrequency)) {
        at(LowFrequency)[*lfe] = 1.0F;
        at(LowFrequency2)[*lfe] = 1.0F;
    }
    for (const Direction& direction : Directions) {
        auto& gains = at(direction.bit);
        if (layout == SpeakerLayout::Stereo) {
            const bool centred = direction.azimuth == 0.0F || direction.azimuth == 180.0F;
            const float level = direction.bit <= 1 ? 1.0F : Minus3dB;
            gains[0] = centred || direction.azimuth < 0.0F ? level : 0.0F;
            gains[1] = centred || direction.azimuth > 0.0F ? level : 0.0F;
        } else if (const auto same = channelOf(info, direction.bit)) {
            gains[*same] = 1.0F;
        } else {
            gains = SpatialPanner::forLayout(layout).gains(positionOf(direction));
        }
    }
    if (layout == SpeakerLayout::Surround51) {
        // The surrounds carry the rear bits; a side pair is the same pair.
        at(SideLeft) = at(BackLeft);
        at(SideRight) = at(BackRight);
    }
}

void BedRouter::route(const SourceChannels& source, Gains& gains) const noexcept {
    std::uint64_t mask = 0;
    for (int index = 0; index < source.count; ++index) {
        mask |= std::uint64_t{1} << source.maskBits[static_cast<std::size_t>(index)];
    }
    const auto has = [mask](int bit) { return (mask >> bit & 1U) != 0; };
    const bool fiveOne = has(2) && has(BackLeft) && has(BackRight) && !has(SideLeft);
    const bool bothPairs = has(BackLeft) && has(SideLeft);
    for (std::size_t index = 0; index < static_cast<std::size_t>(source.count); ++index) {
        int bit = source.maskBits[index];
        // The surrounds of 5.1 stand at 110 degrees: the side pair of 7.1.
        if (fiveOne && layout_ != SpeakerLayout::Stereo && layout_ != SpeakerLayout::Surround51) {
            bit = bit == BackLeft ? SideLeft : bit == BackRight ? SideRight : bit;
        }
        gains[index] = bit < Positions ? gains_[static_cast<std::size_t>(bit)]
                                       : std::array<float, MaxSpeakers>{};
        if (bothPairs && layout_ == SpeakerLayout::Surround51 &&
            (bit == BackLeft || bit == BackRight)) {
            for (float& gain : gains[index]) {
                gain *= Minus3dB;
            }
        }
    }
}
