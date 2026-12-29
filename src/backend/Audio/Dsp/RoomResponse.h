#pragma once

#include "backend/Audio/Spatial/SpeakerLayout.h"

#include <cstdint>
#include <vector>

// The room of a project: one reverb that all tracks send to.
enum class RoomKind : std::uint8_t { Off, SmallRoom, ScoringStage, ConcreteTunnel, OpenCanyon };

struct RoomSettings {
    static constexpr float MaximumDecay = 4.0F;
    static constexpr float MaximumPreDelayMs = 200.0F;

    RoomKind kind = RoomKind::Off;
    float preDelayMs = 0.0F;    // 0 .. MaximumPreDelayMs
    float decaySeconds = 0.45F; // 0.2 .. MaximumDecay: until it is 60 dB lower
    float damping = 0.5F;       // 0 .. 1: how much faster the highs die
    float levelDb = 0.0F;       // -60 .. +12

    // A new choice of room: with the decay and the damping it has by itself.
    static RoomSettings of(RoomKind kind) noexcept;
    RoomSettings clamped() const noexcept;
    bool operator==(const RoomSettings& other) const noexcept {
        return kind == other.kind && preDelayMs == other.preDelayMs && decaySeconds == other.decaySeconds &&
               damping == other.damping && levelDb == other.levelDb;
    }
    bool operator!=(const RoomSettings& other) const noexcept { return !(*this == other); }
};

// What comes back from an impulse, at every speaker but the LFE.
struct RoomResponse {
    SpeakerLayout layout = SpeakerLayout::Stereo;
    int sampleRate = 48000;
    int frames = 0;
    std::vector<int> speakers;  // bus channel of each run
    std::vector<float> samples; // [run][frame]

    const float* run(int index) const noexcept { return samples.data() + static_cast<std::ptrdiff_t>(index) * frames; }
};

// Calculated, the same on every machine: early reflections as the room has
// them, then noise that dies away, faster at the top; every speaker has its
// own, so the room surrounds the listener. All speakers together have the
// energy of the impulse: another decay does not change how loud the room is.
RoomResponse makeRoomResponse(const RoomSettings& settings, SpeakerLayout layout, int sampleRate);
