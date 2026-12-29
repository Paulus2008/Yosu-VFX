#pragma once

#include "SurfaceControls.h"

#include <cstdint>
#include <optional>
#include <vector>

// Mackie Control Universal: MIDI messages of the surface as events, and what it is to
// show as MIDI messages. No connection, no thread.
//
// The V-pots are the pans of the strips (button "Pan") or eight values of the grade
// ("EQ"); pressing one resets it.
class MackieProtocol final {
public:
    using Bytes = std::vector<std::uint8_t>;

    // One short message. None: nothing the program uses.
    std::optional<SurfaceEvent> receive(std::uint8_t status, std::uint8_t first, std::uint8_t second);
    // Messages that bring the surface from what it shows to `state`.
    std::vector<Bytes> show(const SurfaceState& state);
    // The surface shows nothing known: it was just connected.
    void forget();
    bool potsGrade() const noexcept { return potsGrade_; }

    // Way of a fader, 0 .. 16383, and level: 0 dB at three quarters, +10 dB at the top.
    static int positionOf(float decibels) noexcept;
    static float decibelsOf(int position) noexcept;

private:
    SurfaceControl pot(int index) const noexcept;
    void text(std::vector<Bytes>& messages, const std::array<char, 112>& wanted);

    bool potsGrade_ = false;
    std::array<bool, SurfaceStrips + 1> touched_{};
    // What the surface shows; -1: unknown.
    std::array<int, SurfaceStrips + 1> faders_{};
    std::array<int, SurfaceStrips> rings_{};
    std::array<int, 128> lamps_{};
    std::array<int, 10> digits_{};
    std::array<char, 112> text_{};

public:
    MackieProtocol() { forget(); }
};
