#pragma once

#include <QImage>
#include <QSize>

struct VideoFrameDescriptor;

class CpuVideoFrameRenderer final {
    // One pixel for `step` x `step` of a YUV picture.
    static QImage convert(const VideoFrameDescriptor& frame, bool deep, int step);

public:
    // deep = true returns unclamped RGBA32FPx4 for planar 16-bit sources
    // (10/12 bit, 4:2:2 or 4:4:4, alpha) so precision and super-whites
    // survive; 8-bit sources and deep = false return RGBA8888.
    static QImage renderVideoFrame(const VideoFrameDescriptor& frame, bool deep = false);
    // The whole picture small, in 8 bit: reads only the samples it needs, so
    // it costs by the pixels of `room`, not by those of the video. At least as
    // large as fits into `room`, below twice that; never enlarged.
    static QImage renderReduced(const VideoFrameDescriptor& frame, const QSize& room);
    // Fits the source into outputSize. deep = true composes in 32-bit float with
    // smooth scaling for 10/12/16-bit exports. alpha = true keeps the
    // source alpha and leaves the bars transparent instead of black.
    static QImage renderExportFrame(const QImage& source, const QSize& outputSize,
                                    bool deep = false, bool alpha = false);
    // An empty export frame: black, or transparent with alpha (float if deep).
    static QImage emptyExportFrame(const QSize& outputSize, bool deep, bool alpha);
    // Frame blending for frame-rate conversion: (1 - weight) * a + weight * b
    // per premultiplied channel. Deep inputs blend in 32-bit float (values
    // above 1.0 survive), 8-bit inputs in RGBA8. b is scaled to a's size.
    static QImage blendFrames(const QImage& a, const QImage& b, double weight);
};
