#pragma once

#include "backend/Audio/Record/AudioRecorder.h"

#include <vector>

// A recording while it grows, as the timeline shows it on its track.
struct LiveTake {
    int trackId = -1;
    int startFrame = 0;  // where the clip will begin
    int countdown = 0;   // seconds until then; 0: it records
    qint64 peaksUs = 0;  // timeline time of the first peak
    const std::vector<AudioRecorder::Peak>* peaks = nullptr; // AudioRecorder::PeakFrames each
};
