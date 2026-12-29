#include "SurfaceControls.h"

#include <algorithm>

namespace {

constexpr float Silent = -60.0F; // LevelAutomation::MinimumDb

constexpr SurfaceRange pressed(const char* name) { return {name, 0.0F, 1.0F, 1.0F, 0.0F}; }

// In the order of SurfaceControl, a row of eight strips as one entry.
constexpr SurfaceRange Ranges[] = {
    {"Lift X", -1.0F, 1.0F, 0.004F, 0.0F},     {"Lift Y", -1.0F, 1.0F, 0.004F, 0.0F},   {"Lift", -0.5F, 0.5F, 0.002F, 0.0F},
    {"Gamma X", -1.0F, 1.0F, 0.004F, 0.0F},    {"Gamma Y", -1.0F, 1.0F, 0.004F, 0.0F},  {"Gamma", 0.1F, 4.0F, 0.005F, 1.0F},
    {"Gain X", -1.0F, 1.0F, 0.004F, 0.0F},     {"Gain Y", -1.0F, 1.0F, 0.004F, 0.0F},   {"Gain", 0.0F, 4.0F, 0.005F, 1.0F},
    {"Offset X", -1.0F, 1.0F, 0.004F, 0.0F},   {"Offset Y", -1.0F, 1.0F, 0.004F, 0.0F}, {"Offset", -1.0F, 1.0F, 0.002F, 0.0F},
    {"Exposure", -6.0F, 6.0F, 0.02F, 0.0F},  {"Contrast", 0.25F, 4.0F, 0.01F, 1.0F},   {"Pivot", 0.01F, 1.0F, 0.005F, 0.18F},
    {"Saturatn", 0.0F, 3.0F, 0.01F, 1.0F},     {"Soft Clip", 0.0F, 1.0F, 0.01F, 0.0F},
    {"Fader", Silent, 24.0F, 0.2F, 0.0F},      {"Master", Silent, 24.0F, 0.2F, 0.0F},   {"Pan", -1.0F, 1.0F, 0.02F, 0.0F},
    {"Jog", -1000.0F, 1000.0F, 1.0F, 0.0F},    pressed("Mute"),                         pressed("Solo"),
    pressed("Bank <"),    pressed("Bank >"),   pressed("Play"),      pressed("Forward"), pressed("Reverse"), pressed("Stop"),
    pressed("Step >"),    pressed("Step <"),   pressed("Record"),    pressed("Mark In"), pressed("Mark Out"), pressed("Marker"),
    pressed("Next Edit"), pressed("Prev Edit"), pressed("Undo"),     pressed("Redo"),    pressed("Stage >"), pressed("Stage <"),
    pressed("Rst Stage"), pressed("Key"),
};
constexpr int Rows = 4; // of eight strips
static_assert(sizeof(Ranges) / sizeof(Ranges[0]) == SurfaceControlCount - static_cast<std::size_t>(Rows * (SurfaceStrips - 1)));

} // namespace

const SurfaceRange& surfaceRange(SurfaceControl control) {
    std::size_t index = indexOf(control);
    for (const SurfaceControl first : {SurfaceControl::Solo1, SurfaceControl::Mute1, SurfaceControl::Pan1, SurfaceControl::Fader1}) {
        const std::size_t start = indexOf(first);
        if (indexOf(control) >= start) {
            index -= std::min<std::size_t>(indexOf(control) - start, SurfaceStrips - 1);
        }
    }
    return Ranges[index];
}
