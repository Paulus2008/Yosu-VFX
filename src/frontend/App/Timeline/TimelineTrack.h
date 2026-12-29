#pragma once

#include <string>
#include <vector>

enum class TimelineTrackType {
    Video,
    Audio
};

// What the header of a track switches. Muted and Solo of a video track decide
// whether its picture is shown and exported; for the sound the audio mix has
// them (AudioTrackMix), so an audio track only uses Locked.
enum class TrackSwitch { Locked, Muted, Solo };

struct TimelineTrack {
    int id = -1; // never reused while the project is open
    std::string customName; // empty: named by its position
    std::string name;       // what is shown: customName, else "V3", "A1" (given by the model)
    TimelineTrackType type = TimelineTrackType::Video;
    // No edit places, moves, trims or removes clips on this track.
    bool locked = false;
    bool muted = false;
    bool solo = false;

    bool operator==(const TimelineTrack& other) const {
        return id == other.id && type == other.type && locked == other.locked && muted == other.muted &&
               solo == other.solo && customName == other.customName && name == other.name;
    }
};

// Any number of tracks, the video tracks first, each type from the top: the
// first video track is the top of the picture stack.
using TimelineTracks = std::vector<TimelineTrack>;
