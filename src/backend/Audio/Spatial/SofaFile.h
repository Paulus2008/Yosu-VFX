#pragma once

#include "BinauralRenderer.h"

#include <QString>

// Head-related responses from a SOFA file (AES69), read by libmysofa: for
// each speaker of `layout` the measurement next to its direction, resampled
// to `sampleRate`. Levelled so that the centre speaker is as loud at each ear
// as in the stereo downmix (-3 dB); silence all of them start with is cut.
//
// An empty path is the calculated head (HeadModel.h).
// Takes some 100 ms: never on the GUI or audio thread. False with `error`.
bool loadSpeakerResponses(const QString& path, SpeakerLayout layout, int sampleRate,
                          SpeakerResponses* responses, QString* error);
