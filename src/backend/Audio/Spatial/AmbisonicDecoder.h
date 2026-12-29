#pragma once

#include "SoundfieldRotation.h"
#include "SpeakerLayout.h"

#include <array>

// Plays an ambisonic recording (AmbiX: channels in ACN order, SN3D weights,
// 1st to 3rd order) on the speakers of a layout.
//
// All-round decoding (AllRAD; Zotter, Frank 2012): the field is decoded for
// many points spread evenly over the sphere, and SpatialPanner puts these on
// the speakers. So layouts that are far from even, as all of ours are, keep
// directions and loudness. The max-rE weights of each degree keep the sound
// where it comes from in a room with more than one listener. What lies below
// ear height plays at ear height. The LFE gets nothing.
//
// A field with sound from all around is as loud as an object track with the
// same level. Immutable after construction; field() may run on the audio
// thread (no allocation, no lock).
class AmbisonicDecoder final {
public:
    // Gain of each ambisonic channel into each bus channel.
    using Gains = std::array<std::array<float, MaxSpeakers>, MaxAmbisonicChannels>;

    // Built on first use (not on the audio thread: AudioMixPlan::build()).
    static const AmbisonicDecoder& forLayout(SpeakerLayout layout);

    explicit AmbisonicDecoder(SpeakerLayout layout);

    // The decoder for a field turned by `rotation`, for all orders: the
    // channels of degree n still want weight(order, n).
    Gains field(const SoundfieldRotation& rotation) const noexcept;
    float weight(int order, int degree) const noexcept {
        return weights_[static_cast<std::size_t>(order)][static_cast<std::size_t>(degree)];
    }

    // What a wave from this direction (room axes: x right, y front, z up;
    // length 1) is in the ambisonic channels.
    static std::array<float, MaxAmbisonicChannels> encode(const std::array<float, 3>& direction) noexcept;
    // Of its stereo downmix (two cardioids to the left and right): the gain of
    // channel 0 on both sides, and of channel 1 on the left; the right has
    // it with the other sign.
    static constexpr float StereoGain = 0.61237244F;

private:
    Gains plain_{}; // not turned, without the weights
    std::array<std::array<float, MaxAmbisonicOrder + 1>, MaxAmbisonicOrder + 1> weights_{};
};
