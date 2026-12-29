#pragma once

#include "backend/Export/Format/ExportFormat.h"
#include "backend/RenderCore/Frames/VideoFrameDescriptor.h"

#include <QSize>
#include <QString>

// Video clips whose frames name themselves: the left half shows index / 10,
// the right half index % 10, as grey steps of 20. Readable after any codec,
// scaling and colour conversion, so a test sees which frame it got.
namespace fxtest {

constexpr int CodedClipFrames = 96; // at 24 fps

bool writeCodedClip(const QString& path, ExportCodec codec, const QSize& size = QSize(640, 360),
                    int frames = CodedClipFrames, int bitDepth = 8);
// Index read from the picture, -1 without one.
int codedIndex(const VideoFrameDescriptor& frame);
// Source time of a frame of the clip in microseconds.
qint64 codedTimeUs(int frame);

} // namespace fxtest
