#pragma once

#include <QString>

// What a Clean Plate node in temporal mode asks the host for
// (EffectMediaRequest::plate): the screen as neighbouring frames show it
// where the actor covers it now. Pure data; the host runs it on a worker
// (backend/FrameAnalysis, backend/Keying/TemporalPlate.h).
struct PlateRequest {
    QString footage; // Media Bin path; empty = the clip's own picture
    int screen = 0;  // 0 green, 1 blue, 2 red
    float threshold = 0.4F; // as the ScreenMatte pass of the node
    float softness = 0.2F;
    int range = 10; // frames before and after the current one
};
