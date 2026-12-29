#pragma once

#include "backend/Captions/CaptionTrack.h"
#include "backend/Time/RationalTime.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>
#include <vector>

// Data of the timeline edits that touch several clips at once
// (TimelineModel::placeSource, beginTrim, applyTrim). All positions are
// timeline frames.

// Three-point edits. Insert: everything from the playhead on moves right on
// all unlocked tracks. Overwrite: replaces what is there, nothing moves.
// Replace: the clip at the playhead gets the source's picture; its place and
// length stay, and the source's playhead frame lands on the timeline's.
enum class SourceEdit { Insert, Overwrite, Replace };

struct SourceRange {
    std::string path;
    FrameRate rate{0, 1};        // invalid = a still
    std::int64_t frameCount = 0; // own length in its own frames, 0 = unbounded
    int start = 0;               // In point
    int duration = 1;
    int playhead = 0;            // for Replace
    bool video = true;           // which parts are used
    bool audio = false;
    // Separate audio streams (not channels); each gets a clip of its own.
    int audioStreams = 1;
};

// Where the first picture and the first sound of a source go, as positions
// from 0 among the tracks of their type. A track that is not there yet is made
// with the edit.
struct SourcePatch {
    int video = 0;
    int audio = 0;
};

// A choice made in the source monitor, in the source's time.
struct SourceSelection {
    std::string path;
    RationalTime in;
    RationalTime out; // exclusive
    RationalTime playhead;
    bool video = true;
    bool audio = true;
};

enum class EditProblem { None, TrackLocked, NothingToPlace, NoClip, SourceTooShort };

// Time put in at `from` (distance > 0) or cut out before it (< 0): what lies
// from there on moves. The model moves clips and timeline markers with it, the
// caller what else sits on the timeline (keys of the audio tracks).
struct TimeShift {
    int from = 0;
    int distance = 0; // 0: nothing moves

    // Where a frame goes; one in the time that is cut out goes to the cut.
    std::int64_t map(std::int64_t frame) const noexcept {
        return frame >= from ? frame + distance : std::min<std::int64_t>(frame, from + std::min(0, distance));
    }
};
struct TrackShift {
    int trackId = -1;
    TimeShift shift;
};

struct EditResult {
    EditProblem problem = EditProblem::None;
    int clipId = -1;  // the new (or replaced) clip, video first
    int endFrame = 0; // where the next edit continues
    TimeShift shift;  // Insert: on all unlocked tracks
};

// In and Out as the model stores them (out 0: the end of the timeline).
struct TimelineMarks {
    int in = 0;
    int out = 0;

    bool operator==(const TimelineMarks& other) const noexcept { return in == other.in && out == other.out; }
};

// Trims of an edit point or a clip. Ripple: changes one side of the cut, all
// later clips follow. Roll: moves the cut between two neighbours. Slip:
// other pictures in the same place. Slide: moves the clip, its neighbours
// give and take.
enum class TrimTool { Ripple, Roll, Slip, Slide };

// One trim while it is dragged. Every number of every clip involved is a
// linear function of the dragged distance, so the whole trim is this table:
// applying a distance writes base + factor * distance, distance 0 restores
// the clips, and the limits are known from the start.
struct TrimSession {
    struct Change {
        std::size_t index = 0; // in TimelineModel::clips()
        int clipId = -1;
        int start = 0;
        int duration = 0;
        int sourceStart = 0;
        std::int8_t startFactor = 0;
        std::int8_t durationFactor = 0;
        std::int8_t sourceFactor = 0;
    };
    TrimTool tool = TrimTool::Ripple;
    std::vector<Change> changes;
    int minimum = 0;
    int maximum = 0;
    int distance = 0; // applied now
    // The two pictures at the edit: the last frame of `outgoing` and the
    // first of `incoming`; Slip: first and last frame of the clip itself
    // (both ids). -1 = no clip there.
    int outgoing = -1;
    int incoming = -1;

    // Ripple: per track where what follows begins. At a clip's start (`head`)
    // the time that is cut out lies behind the edit point, not before it.
    struct Follower {
        int trackId = -1;
        int from = 0;
        bool trimmed = false; // the track of a trimmed clip
    };
    bool head = false;
    std::vector<Follower> followers;
    // Frames of the timeline markers before the trim (empty: they stay).
    std::vector<std::int64_t> markerFrames;
    std::shared_ptr<const CaptionTrack> captions; // null: they stay

    TimeShift shiftOf(const Follower& follower) const noexcept;
    // What the distance applied now moves, per track, the trimmed clip first.
    std::vector<TrackShift> shifts() const;
};
