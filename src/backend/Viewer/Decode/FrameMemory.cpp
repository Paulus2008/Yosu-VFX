#include "FrameMemory.h"

#include "DecodedPicture.h"

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavutil/common.h>
#include <libavutil/imgutils.h>
}

#include <iterator>

int FrameMemory::getBuffer(AVCodecContext* context, AVFrame* frame, int flags) {
    if (allocator_ && DecodedPicture::isReadable(static_cast<AVPixelFormat>(frame->format))) {
        int width = frame->width;
        int height = frame->height;
        int alignments[AV_NUM_DATA_POINTERS] = {};
        avcodec_align_dimensions2(context, &width, &height, alignments);
        if (allocate(frame, width, height)) {
            return 0;
        }
    }
    return avcodec_default_get_buffer2(context, frame, flags);
}

bool FrameMemory::allocate(AVFrame* frame) {
    return (allocator_ && allocate(frame, FFALIGN(frame->width, 32), FFALIGN(frame->height, 32))) ||
           av_frame_get_buffer(frame, 0) >= 0;
}

bool FrameMemory::allocate(AVFrame* frame, int alignedWidth, int alignedHeight) {
    const auto format = static_cast<AVPixelFormat>(frame->format);
    int strides[4] = {};
    if (av_image_fill_linesizes(strides, format, alignedWidth) < 0) {
        return false;
    }
    std::ptrdiff_t strideBytes[4] = {};
    for (int plane = 0; plane < 4; ++plane) {
        strides[plane] = FFALIGN(strides[plane], 64);
        strideBytes[plane] = strides[plane];
    }
    std::size_t planeSizes[4] = {};
    if (av_image_fill_plane_sizes(planeSizes, format, alignedHeight, strideBytes) < 0) {
        return false;
    }
    std::size_t total = 0;
    std::size_t offsets[4] = {};
    for (int plane = 0; plane < 4; ++plane) {
        offsets[plane] = total;
        total += FFALIGN(planeSizes[plane], 64);
    }
    total += AV_INPUT_BUFFER_PADDING_SIZE;
    std::shared_ptr<FrameBufferBlock> block = allocator_->allocate(total);
    if (!block) {
        return false;
    }
    using Holder = std::shared_ptr<FrameBufferBlock>;
    auto* holder = new Holder(block);
    frame->buf[0] = av_buffer_create(
        block->data, total, [](void* opaque, std::uint8_t*) { delete static_cast<Holder*>(opaque); },
        holder, 0);
    if (!frame->buf[0]) {
        delete holder;
        return false;
    }
    for (int plane = 0; plane < 4; ++plane) {
        frame->data[plane] = planeSizes[plane] ? block->data + offsets[plane] : nullptr;
        frame->linesize[plane] = planeSizes[plane] ? strides[plane] : 0;
    }
    frame->extended_data = frame->data;

    // Blocks are recycled, so an address may come back: the newest block for
    // it wins, expired entries are dropped now and then.
    std::lock_guard<std::mutex> lock(mutex_);
    blocks_[block->data] = block;
    if (blocks_.size() > 256) {
        for (auto it = blocks_.begin(); it != blocks_.end();) {
            it = it->second.expired() ? blocks_.erase(it) : std::next(it);
        }
    }
    return true;
}

std::shared_ptr<const FrameBufferBlock> FrameMemory::blockOf(const AVFrame& frame) {
    if (!frame.buf[0] || frame.buf[1]) {
        return {};
    }
    std::lock_guard<std::mutex> lock(mutex_);
    const auto found = blocks_.find(frame.buf[0]->data);
    return found == blocks_.end() ? nullptr : found->second.lock();
}
