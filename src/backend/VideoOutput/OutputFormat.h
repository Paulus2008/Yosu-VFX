#pragma once

#include "backend/Color/Signal/VideoSignal.h"
#include "backend/Time/RationalTime.h"

#include <QSize>
#include <QString>

#include <cstddef>
#include <cstdint>
#include <memory>
#include <vector>

// How an output picture lies in memory, video levels:
//   Yuv422  "v210", 10 bit: six pixels in four little-endian words
//   Rgb444  "R10l", 10 bit: a pixel in one, red on top, the lowest two bits free
//   Deep422 "P216", 16 bit: all luma, then all pairs of chroma
enum class OutputPacking { Yuv422, Rgb444, Deep422 };

std::size_t outputRowBytes(OutputPacking packing, int width) noexcept;

// What goes out once a frame: a video format of the device.
struct OutputFormat {
    QSize size{1920, 1080};
    FrameRate rate{25, 1};
    OutputPacking packing = OutputPacking::Yuv422;

    std::size_t rowBytes() const noexcept { return outputRowBytes(packing, size.width()); }
    std::size_t bytes() const noexcept { return rowBytes() * static_cast<std::size_t>(size.height()) * (packing == OutputPacking::Deep422 ? 2 : 1); }
    // "1920 × 1080, 25 fps, 10 bit YUV 4:2:2"; the id is for settings.
    QString label() const;
    QString id() const;
    bool operator==(const OutputFormat& o) const { return size == o.size && rate == o.rate && packing == o.packing; }

    // For devices that take anything: HD to DCI 4K at the usual rates.
    static std::vector<OutputFormat> common(const std::vector<OutputPacking>& packings);
};

struct OutputTimecode {
    std::uint8_t hours = 0;
    std::uint8_t minutes = 0;
    std::uint8_t seconds = 0;
    std::uint8_t frames = 0;
    bool dropFrame = false;

    // "HH:MM:SS:FF", before the frames ; for drop-frame. Zero for anything else.
    static OutputTimecode of(const QString& text);
    bool operator==(const OutputTimecode& o) const {
        return hours == o.hours && minutes == o.minutes && seconds == o.seconds && frames == o.frames && dropFrame == o.dropFrame;
    }
};

// One packed picture. It lies in memory the GPU writes and the device reads;
// the memory is used again once nobody holds the picture.
struct OutputPicture {
    std::shared_ptr<const std::byte> bytes;
    OutputFormat format;
    VideoSignal signal;
    float peakNits = VideoSignal::WhiteNits;
    OutputTimecode timecode;
};

// Line `y` as codes of 10 (Deep422: 16) bit: Y, Cb, Cr (the chroma of 4:2:2 twice
// each) or R, G, B; each of the width of the picture. For checks.
void unpackRow(const OutputPicture& picture, int y, std::uint16_t* first, std::uint16_t* second, std::uint16_t* third) noexcept;
