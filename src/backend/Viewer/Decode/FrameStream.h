#pragma once

#include "VideoStreamDecoder.h"

// What VideoStreamDecoder does for one kind of source: a video file of FFmpeg
// or the numbered pictures of a sequence (SequenceStream). The comments there
// say what each function promises.
class FrameStream {
public:
    using FrameSink = VideoStreamDecoder::FrameSink;

    virtual ~FrameStream() = default;
    virtual bool open(const QString& path, QString* error) = 0;
    virtual bool frameAt(qint64 positionUs, DecodedFrame* output, QString* error, const FrameSink& passed) = 0;
    virtual bool next(DecodedFrame* output) = 0;
    virtual bool keyframeAt(qint64 positionUs, DecodedFrame* output, QString* error) = 0;
    virtual bool suits(int scale) const = 0;
    virtual int storedScale() const noexcept = 0;
    virtual bool intraOnly() const noexcept = 0;
    virtual bool usesHardware() const noexcept = 0;
    virtual qint64 frameDurationUs() const noexcept = 0;
    virtual bool continuesTo(qint64 positionUs) const = 0;
    virtual bool endsBefore(qint64 positionUs) const = 0;
    virtual qint64 estimatedCostUs(qint64 positionUs) const = 0;
    virtual int seeks() const noexcept = 0;
};
