#pragma once

#include "TimelineTrack.h"

#include <cstdint>
#include <optional>
#include <vector>

// Rows [first, last) of the timeline.
struct TrackRowRange {
    int first = 0;
    int last = 0;

    bool isEmpty() const noexcept { return first >= last; }
};

// Which row of the timeline shows what: the one table drawing and hit testing
// read. A collapsed track is one row; an opened audio track has a row for each
// channel of its sources below it, and then one for each speaker it plays on.
// Opening one is a matter of the view, the tracks of the project know nothing
// of it.
//
// Video tracks lie from the first down, audio tracks from the last down to the
// first, so that the newest of both meet in the middle:
// V1 V2 V3 V4 | A4 A3 A2 A1.
//
// Flat arrays, built again after an edit of the tracks (a pass over them, in
// the memory of the last one). Heights are in pixels, y counts from the top of
// the first row. Finding a row is a binary search, everything else an index.
class VisualRowMap final {
public:
    static constexpr int MainRow = -1; // channel of the row of a track itself
    static constexpr int FirstOutput = 32; // channel of the row of its first speaker

    // Rows below a track.
    struct Below {
        std::uint8_t sources = 0; // channels of its sounds
        std::uint8_t outputs = 0; // speakers
    };

    static constexpr int MinimumTrackHeight = 22;  // 30 tracks and more at once
    static constexpr int DefaultTrackHeight = 48;
    static constexpr int MaximumTrackHeight = 180; // waveforms and keys to work on
    // Of a channel's row below a track of `trackHeight`.
    static int channelHeight(int trackHeight) noexcept;

    // `below`: of each track, by its index in `tracks`; shorter: none. `only`:
    // the tracks of one type (Audio page).
    void rebuild(const TimelineTracks& tracks, std::optional<TimelineTrackType> only,
                 const std::vector<Below>& below, int trackHeight);

    int count() const noexcept { return static_cast<int>(track_.size()); }
    // Tracks it was built from, shown or not.
    int trackCount() const noexcept { return static_cast<int>(rowOfTrack_.size()); }
    int height() const noexcept { return top_.back(); }

    int topOf(int row) const noexcept { return top_[static_cast<std::size_t>(row)]; }
    int heightOf(int row) const noexcept { return topOf(row + 1) - topOf(row); }
    // Index of the track in TimelineModel::tracks() (and of its lane).
    int trackIndexOf(int row) const noexcept { return track_[static_cast<std::size_t>(row)]; }
    int channelOf(int row) const noexcept { return channel_[static_cast<std::size_t>(row)]; }
    // The speaker of a row, -1: it shows no speaker.
    int outputOf(int row) const noexcept { return channelOf(row) >= FirstOutput ? channelOf(row) - FirstOutput : -1; }
    // The row of a track itself, -1: not shown.
    int rowOfTrack(int trackIndex) const noexcept { return rowOfTrack_[static_cast<std::size_t>(trackIndex)]; }

    // Row at `y`, -1: none.
    int at(int y) const noexcept;
    // The rows that show anything in [from, to).
    TrackRowRange visible(int from, int to) const noexcept;

private:
    std::vector<int> top_{0}; // of each row, and the end of the last one
    std::vector<int> track_;
    std::vector<std::int8_t> channel_;
    std::vector<int> rowOfTrack_;
};
