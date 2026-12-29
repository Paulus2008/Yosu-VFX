#pragma once

#include "RationalTime.h"

#include <QString>

#include <optional>

// Display texts for the time types (the core in RationalTime.h has no Qt).
QString frameRateLabel(const FrameRate& rate);                      // "23.976 fps"
QString frameRateConversionLabel(FrameRateConversion conversion);

// SMPTE timecode on the nominal rate (29.97 -> 30). 29.97 and 59.94 fps count
// drop-frame, written HH:MM:SS;FF: the numbers ;00 and ;01 (59.94: ;00 to
// ;03) do not exist in the first second of a minute, except every tenth, so
// the display follows the clock. No picture is dropped.
bool usesDropFrame(const FrameRate& rate) noexcept;
QString frameTimecode(std::int64_t frame, const FrameRate& rate);
// "+00:00:00:12": a distance.
QString frameDeltaTimecode(std::int64_t frames, const FrameRate& rate);
// A typed position. Digits fill HHMMSSFF from the right ("1500" = 15 s);
// with separators (: ; . ,) the fields do. A sign makes it a distance, whose
// bare digits are frames: "+120", "-24", "+1:00".
struct TimecodeInput {
    bool relative = false;
    std::int64_t frames = 0;
};

// How the frames of a timeline are counted: SMPTE timecode from `start` on, by
// default as frameTimecode() (`dropFrame` off: 29.97 and 59.94 count every number and
// fall behind the clock). It wraps after 24 hours.
struct TimecodeCount {
    FrameRate rate;
    bool dropFrame = false; // only where usesDropFrame(rate)
    std::int64_t start = 0; // the number of frame 0, in frames

    // `start` as text; one that cannot be read counts from 0.
    static TimecodeCount of(const FrameRate& rate, bool dropFrame, const QString& start);
    QString at(std::int64_t frame) const;
    // A typed position as frame of the timeline. One before `start` counts from there
    // ("1500": 15 s into a timeline that begins at one hour).
    std::optional<TimecodeInput> parse(const QString& text) const;
    // The first frame of second `second` of the timecode; and the second a frame is in.
    std::int64_t frameOfSecond(std::int64_t second) const noexcept;
    std::int64_t secondAt(std::int64_t frame) const noexcept;

    bool operator==(const TimecodeCount& o) const { return rate == o.rate && dropFrame == o.dropFrame && start == o.start; }
};

std::optional<TimecodeInput> parseTimecode(const QString& text, const FrameRate& rate);
