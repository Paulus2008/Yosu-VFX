#pragma once

#include <cstdint>

// Solo and mute of the speakers, by channel of the layout: for the ear only,
// neither in the mix nor in an export.
struct SpeakerStates {
    std::uint32_t muted = 0;
    std::uint32_t soloed = 0;

    // Those not heard: muted, or without a solo while another speaker has one.
    std::uint32_t silent() const noexcept { return muted | (soloed != 0 ? ~soloed : 0U); }
    bool isMuted(int channel) const noexcept { return (muted >> channel & 1U) != 0; }
    bool isSoloed(int channel) const noexcept { return (soloed >> channel & 1U) != 0; }
    bool isSilent(int channel) const noexcept { return (silent() >> channel & 1U) != 0; }
    bool operator==(const SpeakerStates& other) const noexcept { return muted == other.muted && soloed == other.soloed; }
};
