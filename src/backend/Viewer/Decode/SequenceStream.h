#pragma once

#include "FrameStream.h"
#include "backend/ImageIO/ImageSequence.h"

#include <memory>
#include <optional>

struct ExrInfo;
struct VideoMetadata;

// The pictures of a sequence (MediaAddress) as a stream of frames, so the
// viewer's prefetch, the caches with the scratch drive, proxies and the export
// treat it like a video.
//
// EXR: only the layer of the address is decoded, straight into the block the
// GPU reads (packed 32-bit float), and made straight there. Scene-linear, as
// ColorState::Working; layers of data keep their numbers. Every other format:
// packed RGBA with 8, 16 or 32 bit, as the file has it.
class SequenceStream final : public FrameStream {
public:
    // A picture source of this class: a pattern, a layer of an EXR, or a
    // format that only sequences read.
    static bool handles(const QString& address);
    // Facts from the names and the header of the first file.
    static bool probe(const QString& address, VideoMetadata* metadata, QString* error);

    // The file of a frame, that of a neighbour where it is missing; empty: none.
    static QString fileAt(const QString& address, std::int64_t frame);

    explicit SequenceStream(std::shared_ptr<FrameBufferAllocator> allocator);
    ~SequenceStream() override;

    bool open(const QString& path, QString* error) override;
    bool frameAt(qint64 positionUs, DecodedFrame* output, QString* error, const FrameSink& passed) override;
    bool next(DecodedFrame* output) override;
    bool keyframeAt(qint64 positionUs, DecodedFrame* output, QString* error) override {
        return frameAt(positionUs, output, error, {});
    }
    bool suits(int) const override { return true; } // always whole
    int storedScale() const noexcept override { return 1; }
    // Any frame is reached at once. Still not "intra only", whose frames nobody
    // keeps: these are large, and scrubbing should not read them again.
    bool intraOnly() const noexcept override { return false; }
    bool usesHardware() const noexcept override { return false; }
    qint64 frameDurationUs() const noexcept override;
    const FrameRate& rate() const noexcept { return rate_; }
    bool continuesTo(qint64 positionUs) const override;
    bool endsBefore(qint64 positionUs) const override;
    qint64 estimatedCostUs(qint64) const override { return costUs_; }
    int seeks() const noexcept override { return 0; }

private:
    int count() const noexcept { return last_ - first_ + 1; }
    int indexAt(qint64 positionUs) const;
    bool deliver(int index, DecodedFrame* output, QString* error);
    bool readExr(const QString& file, VideoFrameDescriptor* picture, QString* error) const;
    void fill(VideoFrameDescriptor* picture, MediaAddress::Missing kind) const;
    bool allocate(VideoFrameDescriptor* picture, const QSize& size, int sampleBits) const;

    std::shared_ptr<FrameBufferAllocator> allocator_;
    MediaAddress address_;
    ImageSequence sequence_;
    FrameRate rate_;
    std::unique_ptr<ExrInfo> exr_; // of the first file; null for other formats
    QSize size_;
    int first_ = 0;
    int last_ = -1;
    int index_ = -1; // last delivered
    qint64 costUs_ = 20000; // running mean
    // Of the last file, while the next number shows it again.
    int heldNumber_ = -1;
    VideoFrameDescriptor held_;
};
