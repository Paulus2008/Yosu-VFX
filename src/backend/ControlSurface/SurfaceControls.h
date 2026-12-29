#pragma once

#include <QString>

#include <array>
#include <cstddef>
#include <cstdint>
#include <limits>

// What a control surface can move, whatever it is made by. A protocol translates its
// messages into SurfaceEvents, the program applies them and hands back SurfaceState.

inline constexpr int SurfaceStrips = 8;

enum class SurfaceControl : std::uint8_t {
    // The chosen grade stage. X and Y of a trackball: the puck of the wheel, -1 .. 1.
    LiftX, LiftY, Lift, GammaX, GammaY, Gamma, GainX, GainY, Gain, OffsetX, OffsetY, Offset,
    Exposure, Contrast, Pivot, Saturation, SoftClip,
    // The strips in sight, and the master. In dB; pan -1 .. 1.
    Fader1, Fader8 = Fader1 + SurfaceStrips - 1, MasterFader,
    Pan1, Pan8 = Pan1 + SurfaceStrips - 1,
    // Frames.
    Jog,
    // Buttons from here on.
    Mute1, Mute8 = Mute1 + SurfaceStrips - 1,
    Solo1, Solo8 = Solo1 + SurfaceStrips - 1,
    BankLeft, BankRight,
    PlayPause, PlayForward, PlayReverse, Stop, StepForward, StepBack, Record,
    MarkIn, MarkOut, AddMarker, NextEdit, PreviousEdit, Undo, Redo,
    NextStage, PreviousStage, ResetStage, GradeKey,
    Count
};
inline constexpr std::size_t SurfaceControlCount = static_cast<std::size_t>(SurfaceControl::Count);

constexpr std::size_t indexOf(SurfaceControl control) noexcept { return static_cast<std::size_t>(control); }
constexpr SurfaceControl stripControl(SurfaceControl first, int strip) noexcept {
    return static_cast<SurfaceControl>(static_cast<int>(first) + strip);
}
constexpr bool isButton(SurfaceControl control) noexcept { return control >= SurfaceControl::Mute1; }
constexpr bool isGrade(SurfaceControl control) noexcept { return control <= SurfaceControl::SoftClip; }

struct SurfaceRange {
    const char* name = ""; // English, at most nine letters: displays are narrow
    float least = 0.0F;
    float most = 1.0F;
    float step = 0.01F; // of one notch of an encoder
    float neutral = 0.0F;
};
const SurfaceRange& surfaceRange(SurfaceControl control);

struct SurfaceEvent {
    enum class Kind : std::uint8_t {
        Turn,  // value: by how much, in the unit of the control
        Set,   // value: to what
        Press, // a button; value unused
        Reset  // to neutral
    };
    SurfaceControl control = SurfaceControl::Count;
    Kind kind = Kind::Press;
    float value = 0.0F;
};
static_assert(sizeof(SurfaceEvent) == 8, "goes through a ring between threads");

// What the surfaces show: motor faders, rings, displays, lamps.
struct SurfaceState {
    static constexpr float Nothing = std::numeric_limits<float>::quiet_NaN(); // no such strip, no clip

    // By control; buttons: 1 = lit.
    std::array<float, SurfaceControlCount> values;
    std::array<QString, SurfaceStrips> names;
    QString timecode;

    SurfaceState() { values.fill(Nothing); }
    float& operator[](SurfaceControl control) noexcept { return values[indexOf(control)]; }
    float operator[](SurfaceControl control) const noexcept { return values[indexOf(control)]; }
};
