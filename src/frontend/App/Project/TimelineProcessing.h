#pragma once

#include "backend/Audio/Mix/AudioMix.h"
#include "backend/Effects/Stack/EffectStack.h"

#include <QJsonObject>

// What the Color, Effects and Audio pages edit for the whole timeline: the
// timeline effect stack (its grade is a "color.correction" instance like any
// other effect, so its position in the stack is free) and the audio mix.
// Clip effects and dissolves live on the clips (TimelineClip). Saved in the
// project ("processing"); the viewer, the mixer and the export read it.
struct TimelineProcessing {
    EffectStack effects;
    AudioMix audioMix;

    QJsonObject toJson() const;
    // Projects of earlier versions stored the grade separately ("grade",
    // "gradeEnabled"); it becomes the first instance of the stack.
    static TimelineProcessing fromJson(const QJsonObject& object);

    bool operator==(const TimelineProcessing& other) const {
        return effects == other.effects && audioMix == other.audioMix;
    }
};
