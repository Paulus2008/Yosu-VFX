#pragma once

#include "App/Timeline/TimelineModel.h"
#include "backend/Audio/Mix/AudioMixdown.h"

// The mix of the timeline's audio clips for an export at `sampleRate`: the
// same strips, positions and layout as in playback.
AudioMixPlan timelineAudioMix(const TimelineModel& timeline, const AudioMix& mix,
                              const FrameRate& frameRate, int sampleRate);
