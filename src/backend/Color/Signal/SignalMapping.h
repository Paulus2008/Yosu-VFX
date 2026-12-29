#pragma once

#include "VideoSignal.h"

// How the codes of the output transform become those a screen takes: another
// curve, other primaries, and less light where the screen has less. The numbers
// are pushed to Shaders/Signal/mapping.glsl, apply() is the same for the CPU.
struct SignalMapping {
    static constexpr float InterfaceNits = 203.0F; // white of the interface on an HDR screen (BT.2408)
    static constexpr float SdrPeakNits = VideoSignal::WhiteNits;

    bool converts = false; // otherwise the codes go out as they are
    VideoSignal from;
    VideoSignal to;
    float sourcePeakNits = SdrPeakNits;
    float targetPeakNits = SdrPeakNits;
    VideoSignal::Matrix primaries{1, 0, 0, 0, 1, 0, 0, 0, 1};

    // An SDR screen shows SDR as it is, whatever its curve (as ever); HDR gets the
    // tone curve of BT.2390. An HDR screen does that itself, from the metadata.
    static SignalMapping between(const VideoSignal& from, float sourcePeakNits, const VideoSignal& to);

    std::array<float, 3> apply(std::array<float, 3> code) const;
    // A colour of the interface (sRGB) in the codes of `to`.
    std::array<float, 3> interfaceColor(std::array<float, 3> srgb) const;
};
