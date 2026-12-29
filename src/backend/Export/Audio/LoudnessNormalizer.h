#pragma once

#include "backend/Audio/Stream/OfflineMix.h"

#include <QString>

#include <functional>
#include <optional>
#include <vector>

// Brings a mix to a target loudness (integrated, ITU-R BS.1770-4) for the audio
// and the video export: finds the gain in front of the limiter with which the
// finished file measures the target. A mix the limiter does not touch then
// needs one pass; otherwise the limiter takes some of the gain away again and
// more passes follow until the result is within Tolerance.

struct LoudnessTarget {
    float lufs;
    const char* label;
};
// What the export dialogs offer beside "Off".
const std::vector<LoudnessTarget>& loudnessTargets();

class LoudnessNormalizer final {
public:
    static constexpr float Tolerance = 0.05F;      // LU
    static constexpr float CeilingDbtp = -1.0F;    // of the limiter, whatever the project says above it
    static constexpr float MaximumTrimDb = 40.0F;  // noise is not made music

    // Sets the limiter of `plan` and calculates its room, once for all passes
    // and the export itself.
    static void prepare(AudioMixPlan& plan);

    // One pass over the whole mix as it is written. `progress` (0 .. 1) may return
    // false to cancel; then, and when a source cannot be read (`error`), the result
    // is empty.
    static std::optional<Loudness> measure(AudioMixPlan plan, SpeakerLayout output, OfflineMix::Form form, qint64 totalSamples,
                                           const std::function<bool(double)>& progress, QString* error, float trim = 1.0F);

    // The gain (linear) for a prepared plan. `progress` (0 .. 1) may return
    // false to cancel; then, and when a source cannot be read (`error`), the
    // result is empty. Silence keeps a gain of 1. A target that the limiter
    // keeps out of reach gets the closest gain.
    static std::optional<float> trimFor(const AudioMixPlan& plan, SpeakerLayout output, OfflineMix::Form form,
                                        qint64 totalSamples, float targetLufs,
                                        const std::function<bool(double)>& progress, QString* error);
};
