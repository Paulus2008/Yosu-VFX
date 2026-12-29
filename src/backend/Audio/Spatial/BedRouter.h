#pragma once

#include "SpeakerLayout.h"

#include <array>

// Puts the channels of a multichannel source (a 5.1 stem, a quad ambience)
// on the speakers of the bus. A bed is already mixed for speakers, so every
// channel goes to its own one at full level, the LFE included. Only where
// the bus has no such speaker:
//
//   5.1 into 7.1   its one surround pair becomes the side pair
//   7.1 into 5.1   side and rear share the surrounds, the rear at -3 dB
//   other          the direction of the speaker is panned (SpatialPanner)
//   Stereo bus     the ITU downmix, as for a whole surround mix
//   no LFE         the LFE is left out, as in the downmix
//
// Immutable after construction; route() may run on the audio thread (no
// allocation, no lock).
class BedRouter final {
public:
    // Gain of each source channel into each bus channel.
    using Gains = std::array<std::array<float, MaxSpeakers>, MaxSourceChannels>;

    // Built on first use (not on the audio thread: AudioMixPlan::build()).
    static const BedRouter& forLayout(SpeakerLayout layout);

    explicit BedRouter(SpeakerLayout layout);

    void route(const SourceChannels& source, Gains& gains) const noexcept;
    // Of one speaker of any layout, by its Speaker::maskBit.
    const std::array<float, MaxSpeakers>& speaker(int maskBit) const noexcept {
        static constexpr std::array<float, MaxSpeakers> Nowhere{};
        return maskBit >= 0 && maskBit < Positions ? gains_[static_cast<std::size_t>(maskBit)] : Nowhere;
    }

private:
    static constexpr int Positions = 40; // mask bits with a known speaker
    std::array<std::array<float, MaxSpeakers>, Positions> gains_{};
    SpeakerLayout layout_;
};
