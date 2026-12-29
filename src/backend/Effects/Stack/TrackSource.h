#pragma once

#include "EffectStack.h"

#include <QString>

#include <cstdint>

// The footage a tracker (Camera Tracker (2D) / (3D)) analyses: the one
// rule shared by the analysis, the Node Viewer and the info lines.
//
// A tracker has a Source input (an optional picture port). From there the
// graph is followed upstream along the main inputs to the first footage:
//   - Media In: the clip's own source (also when Source is open: the
//     default, so trackers of older projects keep analysing their clip);
//   - a Media node: its media file, shifted by its Time Offset.
// Effects between the footage and the tracker (a grade, a blur) are not part
// of the analysis: the tracker reads decoded frames, not rendered ones
// (`throughEffects` tells). A generator (Background, Render 3D …) has no
// footage: `kind` None and `reason` say so.
struct TrackSource {
    enum class Kind { None, Clip, Media };
    Kind kind = Kind::None;
    int footage = EffectStack::Unconnected; // Media In or the Media node
    QString media;                          // Media: the bin path
    std::int64_t frameOffset = 0;           // Media: Time Offset (timeline frames)
    int fit = 0;                            // Media: MediaFit, how it lies in the picture
    bool wired = false;                     // Source is connected (else: Media In)
    bool throughEffects = false;            // nodes between footage and tracker
    QString reason;                         // None: why there is no footage

    // One line for the panel and the Node Viewer, e.g. "Media: shot.mov".
    QString describe() const;
};

// `frame`: clip source frame for keyframed values (Time Offset).
TrackSource trackSource(const EffectStack& stack, int trackerNodeId, std::int64_t frame = 0);
