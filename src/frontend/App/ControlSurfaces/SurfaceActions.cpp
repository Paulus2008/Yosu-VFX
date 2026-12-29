#include "SurfaceActions.h"

#include "App/Color/Controls/ToneBalance.h"

#include <algorithm>
#include <cmath>
#include <initializer_list>

namespace {

using Control = SurfaceControl;

struct Tone {
    std::array<float, 3> ColorCorrection::*member;
    float range;
};
constexpr Tone Tones[] = {{&ColorCorrection::lift, ToneBalance::NarrowRange},
                          {&ColorCorrection::power, ToneBalance::WideRange},
                          {&ColorCorrection::slope, ToneBalance::WideRange},
                          {&ColorCorrection::offset, ToneBalance::NarrowRange}};
constexpr float ColorCorrection::*Numbers[] = {&ColorCorrection::exposureStops, &ColorCorrection::contrast, &ColorCorrection::pivot, &ColorCorrection::saturation,
                                               &ColorCorrection::softClip};

} // namespace

float SurfaceActions::moved(const SurfaceEvent& event, float value) {
    const SurfaceRange& range = surfaceRange(event.control);
    const float next = event.kind == SurfaceEvent::Kind::Turn ? value + event.value : event.kind == SurfaceEvent::Kind::Set ? event.value : range.neutral;
    return std::isfinite(next) ? std::clamp(next, range.least, range.most) : value;
}

float SurfaceActions::gradeValue(const ColorCorrection& correction, SurfaceControl control) {
    if (!isGrade(control)) {
        return SurfaceState::Nothing;
    }
    const std::size_t index = indexOf(control);
    if (index >= indexOf(Control::Exposure)) {
        return correction.*Numbers[index - indexOf(Control::Exposure)];
    }
    const Tone& tone = Tones[index / 3];
    const ToneBalance::Split split = ToneBalance::split(correction.*tone.member, tone.range);
    return index % 3 == 0 ? split.x : index % 3 == 1 ? split.y : split.master;
}

bool SurfaceActions::apply(const SurfaceEvent& event, ColorCorrection* correction) {
    if (!isGrade(event.control) || event.kind == SurfaceEvent::Kind::Press) {
        return false;
    }
    const float before = gradeValue(*correction, event.control);
    const float next = moved(event, before);
    if (next == before) {
        return false;
    }
    const std::size_t index = indexOf(event.control);
    if (index >= indexOf(Control::Exposure)) {
        correction->*Numbers[index - indexOf(Control::Exposure)] = next;
        return true;
    }
    const Tone& tone = Tones[index / 3];
    ToneBalance::Split split = ToneBalance::split(correction->*tone.member, tone.range);
    (index % 3 == 0 ? split.x : index % 3 == 1 ? split.y : split.master) = next;
    // The puck stays in the wheel.
    if (const float length = std::hypot(split.x, split.y); length > 1.0F && index % 3 != 2) {
        split.x /= length;
        split.y /= length;
    }
    correction->*tone.member = ToneBalance::join(split, tone.range);
    return true;
}

int SurfaceActions::stripOf(SurfaceControl control) {
    for (const Control first : {Control::Fader1, Control::Pan1, Control::Mute1, Control::Solo1}) {
        const int strip = static_cast<int>(control) - static_cast<int>(first);
        if (strip >= 0 && strip < SurfaceStrips) {
            return strip;
        }
    }
    return -1;
}

float SurfaceActions::stripValue(const AudioTrackMix& track, SurfaceControl control, std::int64_t frame) {
    if (control >= Control::Solo1) {
        return track.solo ? 1.0F : 0.0F;
    }
    if (control >= Control::Mute1) {
        return track.mute ? 1.0F : 0.0F;
    }
    return control >= Control::Pan1 ? track.pan : track.gain.at(frame);
}

bool SurfaceActions::apply(const SurfaceEvent& event, AudioTrackMix* track, std::int64_t frame) {
    if (stripOf(event.control) < 0) {
        return false;
    }
    if (isButton(event.control)) {
        bool& state = event.control >= Control::Solo1 ? track->solo : track->mute;
        state = !state;
        return true;
    }
    const float before = stripValue(*track, event.control, frame);
    const float next = moved(event, before);
    if (next == before || event.kind == SurfaceEvent::Kind::Press) {
        return false;
    }
    if (event.control >= Control::Pan1) {
        track->pan = next;
    } else {
        track->gain.edit(frame, next);
    }
    return true;
}
