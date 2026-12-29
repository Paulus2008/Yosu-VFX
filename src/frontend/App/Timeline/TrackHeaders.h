#pragma once

#include "TimelineTrack.h"

#include <QPoint>
#include <QRect>
#include <QString>

#include <array>

class QPainter;

// The header of a row, left of the clips. Of a track: the patch column, where
// the badge of the source monitor sits ("V1", "A1": its picture or sound goes
// to this track), the arrow that opens the channels of an audio track, the
// name, and mute, solo and lock, for an audio track also the switch that arms
// it for a recording (with the level of the input along the lower edge); a high
// row has the name above the buttons, a low one has all of it side by side. Of
// a channel: its name, mute, solo and a level meter; of a speaker the track
// plays on: its name and a wide meter with peak hold and a clip light. Only
// geometry and drawing; what a click does is the business of the timeline.
class TrackHeaders final {
public:
    enum class Part { Name, Patch, Expand, Mute, Solo, Lock, Arm };

    static constexpr int Width = 140;
    static constexpr int PatchWidth = 26;

    struct State {
        bool muted = false;
        bool solo = false;
        bool patched = false;    // the badge is here
        bool patchHover = false; // the badge is being dragged here
        bool highlighted = false;
        bool expandable = false; // an audio track
        bool expanded = false;
        bool armed = false;
        bool recording = false;
        std::array<float, 2> input{}; // linear peaks while armed
    };
    struct Channel {
        QString label;
        bool muted = false; // switched off
        bool solo = false;
        bool silent = false; // not heard, for whatever reason
        float level = 0.0F;  // linear peak
    };
    struct Output {
        QString label;
        float level = 0.0F;
        float hold = 0.0F;
        bool clipped = false;
    };

    // The part of a track's row under `position`, relative to the top left
    // corner of the header; `height` of the row.
    static Part partAt(const QPoint& position, int height, bool video) noexcept;
    static QRect rectOf(Part part, int height) noexcept; // relative, too
    // The same for the row of a channel: Mute, Solo or Name.
    static Part channelPartAt(const QPoint& position, int height) noexcept;
    static QRect channelRectOf(Part part, int height) noexcept;

    static void paint(QPainter& painter, const QRect& area, const TimelineTrack& track, const State& state);
    static void paintChannel(QPainter& painter, const QRect& area, const Channel& channel);
    static void paintOutput(QPainter& painter, const QRect& area, const Output& output);
};
