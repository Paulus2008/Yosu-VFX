#pragma once

#include "backend/RenderCore/Frames/VideoFrameDescriptor.h"

#include <QString>

#include <functional>
#include <memory>

class FrameStream;

// One decoded picture with its place in the stream (source time, relative to
// the stream start; picture.ptsUs is its start).
struct DecodedFrame {
    VideoFrameDescriptor picture;
    qint64 durationUs = 0;
    bool keyframe = false;

    bool isValid() const { return picture.hasGpuData() || picture.deep; }
    // The frame shown at `positionUs`: the nearest one, half a frame of
    // tolerance for the microsecond rounding; longer frames (variable frame
    // rate) stay up for their whole duration.
    bool covers(qint64 positionUs) const {
        const qint64 half = durationUs / 2;
        return positionUs >= picture.ptsUs - half && positionUs < picture.ptsUs + durationUs - half;
    }
};

// Frame-exact decoding of one source: the video stream of a file, any codec
// FFmpeg knows (H.264, HEVC, AV1, DNxHD / DNxHR, ProRes ...), or a sequence of
// pictures (MediaAddress, SequenceStream). Not thread-safe; owned by the
// decoder thread (FFmpegVideoDecoder).
//
// - Long-GOP: seeks to the keyframe before the wanted frame and decodes up to
//   its exact timestamp; frames just ahead are reached without a seek.
// - Intra-only codecs skip packets up to the wanted frame undecoded.
// - Hardware (HardwareDecoding) when it takes the stream, else, at the first
//   refused frame, software with frame threads. Callers see no difference.
class VideoStreamDecoder final {
public:
    struct Options {
        std::shared_ptr<FrameBufferAllocator> allocator; // see FrameMemory
        bool hardware = true;
        // 2 or 4: pictures larger than ScaledFrom may come at a half or a
        // quarter of their size (VideoFrameDescriptor::storedScale) if the
        // hardware scales; the others stay complete.
        int scale = 1;
    };
    static constexpr int ScaledFrom = 4096 * 2304; // pixels; below a full frame costs little
    // Frames passed on the way to the wanted one; false stops the decode.
    using FrameSink = std::function<bool(const DecodedFrame&)>;

    explicit VideoStreamDecoder(Options options);
    ~VideoStreamDecoder();
    VideoStreamDecoder(const VideoStreamDecoder&) = delete;
    VideoStreamDecoder& operator=(const VideoStreamDecoder&) = delete;

    bool open(const QString& path, QString* error);

    // The frame shown at `positionUs` (past the end: the last frame).
    // `passed` gets every earlier frame decoded for it. False with an empty
    // error: `passed` stopped it.
    bool frameAt(qint64 positionUs, DecodedFrame* output, QString* error, const FrameSink& passed = {});
    // The frame after the last decoded one; false at the end of the stream.
    bool next(DecodedFrame* output);
    // Only the keyframe at or before `positionUs`: one decoded frame.
    bool keyframeAt(qint64 positionUs, DecodedFrame* output, QString* error);

    // Opened anew for `scale`, the pictures would be the same size.
    bool suits(int scale) const;
    int storedScale() const noexcept; // of its pictures
    bool intraOnly() const noexcept;
    bool usesHardware() const noexcept;
    // Of the stream's frame rate, 0 if unknown.
    qint64 frameDurationUs() const noexcept;
    // `positionUs` is reached by decoding on, without a seek.
    bool continuesTo(qint64 positionUs) const;
    // The container says that the video has ended at `positionUs`; false if it
    // does not say how long it is.
    bool endsBefore(qint64 positionUs) const;
    // Estimated time frameAt(positionUs) takes, from the measured decode
    // time per frame and the distance to the last frame or keyframe.
    qint64 estimatedCostUs(qint64 positionUs) const;
    int seeks() const noexcept;

private:
    Options options_;
    std::unique_ptr<FrameStream> stream_; // since open()
};
