#pragma once

#include "SpeakerLayout.h"

#include <array>
#include <cstdint>

// The channels of a source by name, ready to be drawn and masked: one entry
// per channel in the order in which they are decoded. Speakers have the short
// names of ITU-R BS.2051 / SMPTE (L, R, C, LFE, Ls, Rs, Lrs, Rrs, Ltf, Rtf,
// Lw, Rw), a sound field those of its components (ACN order, SN3D: W, Y, Z,
// X, V ..). A plain value, made once per source; naming a channel is an index.
struct ChannelLayoutDescriptor {
    int count = 0; // 0: unknown; a mono file has one, whatever is decoded
    int ambisonicOrder = 0;
    std::array<const char*, MaxSourceChannels> labels{};
    // The channels that are low frequency effects, by bit.
    std::uint16_t lowFrequency = 0;

    // `kind`: what the user takes a file with many channels for.
    static ChannelLayoutDescriptor of(const SourceChannels& source,
                                      MultichannelKind kind = MultichannelKind::Automatic) noexcept;

    const char* label(int channel) const noexcept {
        return channel >= 0 && channel < count ? labels[static_cast<std::size_t>(channel)] : "";
    }
    // "Stereo", "5.1", "7.1.2", "9.1", "Ambisonics 3", else "12 ch".
    QString name() const;

    bool operator==(const ChannelLayoutDescriptor& other) const noexcept {
        return count == other.count && ambisonicOrder == other.ambisonicOrder && labels == other.labels &&
               lowFrequency == other.lowFrequency;
    }
    bool operator!=(const ChannelLayoutDescriptor& other) const noexcept { return !(*this == other); }
};
