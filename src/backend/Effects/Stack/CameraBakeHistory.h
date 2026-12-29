#pragma once

#include "EffectKeyframes.h"

#include <QJsonArray>
#include <QString>

#include <cstdint>
#include <vector>

// Undo for Bake to Keyframes of a Camera Tracker (3D), kept in the project
// (EffectInstance::bakeHistory of the tracker node, JSON "bakeHistory"), so
// it survives saving, loading and any other edit in between.
//
// A step holds, for every camera it baked, exactly the values the bake
// changed (translate, rotate, focal length, Track Mode, lens distortion):
// the static value and the keys of each before the bake. Undoing a step
// restores those values only, so later edits of other camera values (gate,
// clipping, a new wire) stay. Several bakes stack; Undo Bake takes the
// newest. At most MaximumSteps are kept (the oldest goes first).
struct CameraBakeChannel {
    int valueIndex = 0;
    float value = 0.0F;   // the static value
    KeyframeTrack keys;   // empty: the value was not animated
    bool operator==(const CameraBakeChannel& o) const {
        return valueIndex == o.valueIndex && value == o.value && keys == o.keys;
    }
};

struct CameraBakeCamera {
    int nodeId = 0;
    std::vector<CameraBakeChannel> channels;
    bool operator==(const CameraBakeCamera& o) const { return nodeId == o.nodeId && channels == o.channels; }
};

struct CameraBakeStep {
    std::int32_t keys = 0; // keys the bake wrote (for the status)
    std::vector<CameraBakeCamera> cameras;
    bool operator==(const CameraBakeStep& o) const { return keys == o.keys && cameras == o.cameras; }
};

struct CameraBakeHistory {
    static constexpr std::size_t MaximumSteps = 16;
    std::vector<CameraBakeStep> steps; // oldest first

    bool isEmpty() const noexcept { return steps.empty(); }
    // A copy with `step` added (the oldest dropped beyond MaximumSteps).
    CameraBakeHistory pushed(CameraBakeStep step) const;
    // A copy without the newest step.
    CameraBakeHistory popped() const;
    // Keys moved to another timeline rate (as the cameras' own keys).
    void rescale(const FrameRate& from, const FrameRate& to);

    QJsonArray toJson() const;
    static CameraBakeHistory fromJson(const QJsonArray& array);
    bool operator==(const CameraBakeHistory& o) const { return steps == o.steps; }
    bool operator!=(const CameraBakeHistory& o) const { return !(*this == o); }
};
