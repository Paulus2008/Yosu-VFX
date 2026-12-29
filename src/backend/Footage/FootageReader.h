#pragma once

#include "backend/Time/ClipRetime.h"
#include "backend/Time/RationalTime.h"

#include <QImage>
#include <QString>

#include <cstdint>
#include <memory>

// The pictures of one footage file for background work (trackers, AI mattes,
// clean plates): its own FFmpeg decoder session, so the viewer's decoders
// and queues are never touched. One thread at a time.
//
// Frames are addressed like keyframes (timeline-rate frames since the source
// start) and mapped onto the source's own frames with mapToSourceFrame() and
// the timeline's conversion rule, as the viewer and the export do. Reading
// forward decodes sequentially; a jump back or far ahead seeks to the
// keyframe before it and decodes up to the frame.
class FootageReader final {
public:
    struct Options {
        QString path;
        FrameRate timelineRate{24, 1};
        // The source's own time base; invalid for stills.
        FrameRate sourceRate{0, 1};
        std::int64_t sourceFrameCount = 0;
        FrameRateConversion conversion = FrameRateConversion::Nearest;
        int analysisHeight = 540; // 0 = the source's own height (never upscaled)
        // Clockwise display rotation of the picture; -1 = as the viewer shows
        // the file (its display matrix): rotated footage (phones) is read
        // upright.
        int rotationDegrees = -1;
        // Added to every requested frame before the rate mapping: the Time
        // Offset of a Media node (TrackSource), 0 for the clip itself.
        std::int64_t frameOffset = 0;
        // The speed of a retimed clip: its frames count retimed time.
        ClipRetime retime;
        // A still that is already loaded; the file is then not read.
        QImage still;
    };
    // Luma: Grayscale16. Color: RGBA64 in the media's colour space with the
    // matrix the viewer uses (float stills stay float), straight alpha.
    enum class Samples { Luma, Color };

    FootageReader();
    ~FootageReader();
    FootageReader(const FootageReader&) = delete;
    FootageReader& operator=(const FootageReader&) = delete;

    bool open(const Options& options, Samples samples, QString* error = nullptr);
    bool isOpen() const noexcept;
    // Size of the pictures, as shown (turned).
    QSize size() const noexcept;
    // As opened; the source rate is the container's if none was given.
    const Options& options() const noexcept;

    // The picture of a timeline-rate frame; past the end the last one. Null
    // if it cannot be decoded.
    QImage frame(std::int64_t frame);
    // The source's own frame shown for `frame` (0 for stills).
    static std::int64_t sourceFrameOf(const Options& options, std::int64_t frame);

    // Diagnostics and tests.
    int rotationDegrees() const noexcept; // the rotation applied (0, 90, 180, 270)
    int seeks() const noexcept;
    int decodedFrames() const noexcept;

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};
