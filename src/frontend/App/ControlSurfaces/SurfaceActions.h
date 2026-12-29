#pragma once

#include "backend/Audio/Mix/AudioMix.h"
#include "backend/ControlSurface/SurfaceControls.h"
#include "backend/Effects/Grading/ColorCorrection.h"

// What the controls of a surface mean for the grade and the mix. Values stay in the
// range of the control.
namespace SurfaceActions {

float gradeValue(const ColorCorrection& correction, SurfaceControl control);
// False: the event is not about the grade or changes nothing.
bool apply(const SurfaceEvent& event, ColorCorrection* correction);

// The strip a fader, pan, mute or solo belongs to, -1 for all others.
int stripOf(SurfaceControl control);
float stripValue(const AudioTrackMix& track, SurfaceControl control, std::int64_t frame);
bool apply(const SurfaceEvent& event, AudioTrackMix* track, std::int64_t frame);

// Turned, set or reset, from `value`.
float moved(const SurfaceEvent& event, float value);

} // namespace SurfaceActions
