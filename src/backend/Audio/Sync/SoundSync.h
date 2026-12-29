#pragma once

#include "backend/Audio/Decode/AudioSourceRef.h"

#include <atomic>
#include <optional>
#include <vector>

// Finds how recordings of one event lie to each other in time, by their sound:
// cameras, a recorder, a phone, each with its own level and room.
//
// What they have in common is when something gets loud. So of each only the
// course of its loudness is kept (SoundCourse, 200 values a second, under 3 MB
// an hour), without its slow changes, and two courses are correlated at every
// distance (in blocks, by Fft). An echo makes a sound get loud late, so that
// is some 15 ms off, in a hall 30. refine() then listens to a few places of both
// files and compares only the phases (GCC-PHAT): every frequency counts alike,
// so what comes straight stands out from the room. Any thread.
namespace SoundSync {

constexpr int Rate = 200; // values per second: 5 ms, less than half a frame at 60 fps

using SoundCourse = std::vector<float>;

// Empty: no sound that can be read, or cancelled.
SoundCourse courseOf(const AudioSourceRef& source, const std::atomic<bool>& cancelled);

struct Match {
    double seconds = 0.0;    // `b` began this much after `a`
    double likeness = 0.0;   // 0 .. 1 at that distance
    double distinction = 0.0; // how far above the next best distance; 1: no better
    // Not chance: the distance belongs to the recordings.
    bool sure() const noexcept { return likeness > 0.15 && distinction > 1.35; }
};
// Nothing if one of them is silent or shorter than a second.
std::optional<Match> match(const SoundCourse& a, const SoundCourse& b, const std::atomic<bool>& cancelled);

struct Recording {
    const AudioSourceRef& source;
    const SoundCourse& course;
};
// Match::seconds to well below a millisecond; nothing if the files do not
// agree on one time near it (then the match is as good as it gets).
std::optional<double> refine(const Recording& a, const Recording& b, const Match& match, const std::atomic<bool>& cancelled);

} // namespace SoundSync
