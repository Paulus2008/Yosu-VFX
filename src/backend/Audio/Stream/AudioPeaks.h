#pragma once

#include "backend/Audio/Spatial/SpeakerLayout.h"

#include <QString>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

// Peak envelope of one audio source, or of a stretch of it: for every channel
// the largest absolute sample per `framesPerPeak` frames at `sampleRate`,
// frame 0 the media origin (as AudioSourceReader delivers it). 16 bits a
// value, the channels of one moment side by side: ten channels of a whole
// film take a few ten MiB, stereo as much as one float would.
struct AudioPeaks {
    static constexpr int FramesPerPeak = 256; // of a whole source
    static constexpr int AllChannels = -1;
    static constexpr float Scale = 1.0F / 16384.0F; // up to +12 dBFS

    QString path;
    int sampleRate = 0;
    int framesPerPeak = FramesPerPeak;
    qint64 firstFrame = 0; // of the stretch
    qint64 frames = 0;
    SourceChannels source; // what the file has
    int width = 1;         // values per moment: a mono file has one
    std::vector<std::uint16_t> values;
    QString error;

    bool ok() const noexcept { return error.isEmpty(); }
    double durationSeconds() const noexcept {
        return sampleRate > 0 ? static_cast<double>(frames) / sampleRate : 0.0;
    }
    qint64 count() const noexcept { return static_cast<qint64>(values.size()) / width; }
    std::size_t bytes() const noexcept { return values.capacity() * sizeof(std::uint16_t); }
    float at(qint64 index, int channel) const noexcept {
        return static_cast<float>(values[static_cast<std::size_t>(index * width + channel)]) * Scale;
    }

    static std::uint16_t encoded(float peak) noexcept {
        return static_cast<std::uint16_t>(std::clamp(std::round(peak / Scale), 0.0F, 65535.0F));
    }
    // The peaks of `count` interleaved frames of `stride` values behind the
    // ones that are there; only the last call may end within a peak.
    void append(const float* samples, int count, int stride);
    // The largest peak over [first, last) of one channel, or of all.
    float peakBetween(qint64 first, qint64 last, int channel = AllChannels) const noexcept;
};
