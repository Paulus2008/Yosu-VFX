#pragma once

#include "backend/RenderCore/Frames/FrameBufferAllocator.h"

extern "C" {
#include <libavutil/pixfmt.h>
}

#include <cstdint>
#include <memory>
#include <mutex>
#include <unordered_map>

struct AVCodecContext;
struct AVFrame;

// Frames in memory of a FrameBufferAllocator (GPU-readable host memory), so
// the viewer uploads them without a copy: software decoders write into it
// (get_buffer2), surfaces of hardware decoders are transferred into it.
// Without an allocator, or when it is exhausted, FFmpeg's own memory is used.
class FrameMemory final {
public:
    explicit FrameMemory(std::shared_ptr<FrameBufferAllocator> allocator)
        : allocator_(std::move(allocator)) {}

    // AVCodecContext::get_buffer2 body; called by decoder threads.
    int getBuffer(AVCodecContext* context, AVFrame* frame, int flags);

    // Buffers for frame->format / width / height; false on failure.
    bool allocate(AVFrame* frame);

    // The allocator block behind `frame`, or null.
    std::shared_ptr<const FrameBufferBlock> blockOf(const AVFrame& frame);

private:
    bool allocate(AVFrame* frame, int alignedWidth, int alignedHeight);

    std::shared_ptr<FrameBufferAllocator> allocator_;
    std::mutex mutex_;
    std::unordered_map<const std::uint8_t*, std::weak_ptr<FrameBufferBlock>> blocks_;
};
