#pragma once

#include "backend/Geometry/PictureWindow.h"
#include "backend/Time/RationalTime.h"

#include <QRect>
#include <QSize>
#include <QString>
#include <QStringList>

#include <cstdint>

// What the timeline needs to know about a source: its own timebase and
// exact length.
struct VideoMetadata {
    qint64 durationMs = 0;            // display / legacy
    FrameRate frameRate{0, 1};        // source timebase; invalid if unknown
    std::int64_t frameCount = 0;      // length in source frames; 0 = unknown
    QSize size;                       // as stored, before rotationDegrees
    int rotationDegrees = 0;          // clockwise, how it is shown
    double pixelAspect = 1.0;         // width of a stored pixel in heights
    QString codec;                    // FFmpeg name (h264, hevc, prores ...)
    QString pixelFormat; // FFmpeg name (yuv420p10le ...)
    QString colour;      // primaries / transfer as stated; empty = not stated
    bool hasAlpha = false;
    // Picture sequences (SequenceStream): the format within `size` (empty = all
    // of it), the layers, the number of the first picture and the gaps.
    QRect display;
    QStringList layers;
    int firstNumber = 0;
    bool statesRate = true; // else `frameRate` is a guess
    int missingFrames = 0;
    int audioStreams = 0;
    int audioChannels = 0; // of the first sound stream
    // Of the first frame, as the file states it ("01:00:00:00", ';' before the
    // frames of drop-frame), and its camera reel; empty = not stated.
    QString startTimecode;
    QString reel;
    // As shown.
    PictureShape shape() const {
        return rotationDegrees % 180 == 0 ? PictureShape::inFile(size, display, pixelAspect)
                                          : PictureShape{size.transposed(), 1.0 / pixelAspect};
    }
    bool hasAudio() const noexcept { return audioStreams > 0; }
    // How the file says its alpha is stored (codec data, QuickTime header).
    enum class Alpha { Unknown, Straight, Premultiplied } alpha = Alpha::Unknown;
    bool valid() const { return frameRate.isValid() && frameCount > 0; }
};

// Reads the facts about a video without decoding it.
namespace VideoProbe {

// False when the file cannot be opened or holds no video; a sequence
// (MediaAddress): when it has no readable picture.
bool read(const QString& path, VideoMetadata* metadata);

} // namespace VideoProbe
