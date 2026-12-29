#pragma once

#include <cstdint>
#include <string>
#include <vector>

// Exact time arithmetic for the timeline. Pure C++ (no Qt), so the timeline
// model stays testable without Qt. Nothing in the edit, playback or
// export path stores time as double or rounded milliseconds: positions are
// whole frames of a FrameRate, source times are RationalTime (seconds as an
// exact fraction), audio positions are whole samples. Doubles appear only
// for display and for blend weights.

// Exact time in seconds: num / den, den > 0, always reduced.
struct RationalTime {
    std::int64_t num = 0;
    std::int64_t den = 1;

    constexpr RationalTime() = default;
    RationalTime(std::int64_t numerator, std::int64_t denominator);

    static RationalTime fromMicroseconds(std::int64_t microseconds);

    RationalTime operator+(const RationalTime& other) const;
    RationalTime operator-(const RationalTime& other) const;
    RationalTime operator*(std::int64_t factor) const;
    bool operator==(const RationalTime& other) const;
    bool operator!=(const RationalTime& other) const { return !(*this == other); }
    bool operator<(const RationalTime& other) const;
    bool operator<=(const RationalTime& other) const { return !(other < *this); }
    bool operator>(const RationalTime& other) const { return other < *this; }

    // value * scale, rounded toward negative infinity / to nearest (ties up).
    std::int64_t floorScaled(std::int64_t scaleNum, std::int64_t scaleDen = 1) const;
    std::int64_t roundScaled(std::int64_t scaleNum, std::int64_t scaleDen = 1) const;
    // Rounded to the nearest microsecond (for decoder and player APIs).
    std::int64_t toMicroseconds() const;
};

// A frame (or tick) rate as an exact fraction: num frames per den seconds,
// e.g. 24000/1001 for 23.976 fps or 48000/1 for audio samples.
struct FrameRate {
    std::int64_t num = 24;
    std::int64_t den = 1;

    constexpr FrameRate() = default;
    constexpr FrameRate(std::int64_t numerator, std::int64_t denominator)
        : num(numerator), den(denominator) {}

    bool isValid() const { return num > 0 && den > 0; }
    bool operator==(const FrameRate& other) const;
    bool operator!=(const FrameRate& other) const { return !(*this == other); }

    // Start time of frame `frame`: frame * den / num seconds (exact).
    RationalTime timeOfFrame(std::int64_t frame) const;
    RationalTime frameDuration() const { return timeOfFrame(1); }
    // Index of the frame containing `time` (floor) and the nearest frame
    // boundary (round, ties up).
    std::int64_t frameAt(const RationalTime& time) const;
    std::int64_t nearestFrame(const RationalTime& time) const;
    // Converts a frame count of this rate into frames of `target` (nearest).
    std::int64_t rescaleFrames(std::int64_t frames, const FrameRate& target) const;

    // Integer frames per second used for timecode (24000/1001 -> 24).
    int nominalFramesPerSecond() const;
    double framesPerSecond() const; // display only
    std::string id() const;         // "24000/1001" (project files)
    static FrameRate fromId(const std::string& id, const FrameRate& fallback);
    // Snaps a measured rate (e.g. from container metadata) to the standard
    // NTSC fractions when within 0.01 fps, otherwise a /1000 fraction.
    static FrameRate fromDouble(double framesPerSecond);
    static const std::vector<FrameRate>& timelinePresets();
};

// What happens when the source rate differs from the timeline rate.
enum class FrameRateConversion {
    // Show the source frame that is on screen at the target time (floor):
    // frames repeat (slower source) or are skipped (faster source).
    Hold,
    // Nearest source frame to the target time; repeats/drops are spread
    // symmetrically.
    Nearest,
    // Blend the two neighbouring source frames weighted by the position in
    // between. Optical flow is not implemented.
    Blend
};

std::string frameRateConversionId(FrameRateConversion conversion);
FrameRateConversion frameRateConversionFromId(const std::string& id);
// Display texts: backend/Time/TimeText.h (Qt).

// The source frame(s) to show for one target time.
struct SourceFrameMapping {
    std::int64_t frame = 0;     // primary source frame
    std::int64_t nextFrame = 0; // second frame for Blend (== frame otherwise)
    double blend = 0.0;         // weight of nextFrame in [0, 1)
    RationalTime frameTime;     // exact start time of `frame` in the source

    bool needsBlend() const { return nextFrame != frame && blend > 0.0; }
};

// The own time base of a video source: its rate and length in its own
// frames (0 = unknown).
struct MediaTimebase {
    FrameRate rate;
    std::int64_t frameCount = 0;
};

// Maps an exact source time onto source frames. `frameCount` > 0 clamps to
// the last frame; 0 means unknown length.
SourceFrameMapping mapToSourceFrame(const RationalTime& sourceTime, const FrameRate& sourceRate,
                                    FrameRateConversion conversion,
                                    std::int64_t frameCount = 0);
