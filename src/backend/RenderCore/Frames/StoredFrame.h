#pragma once

#include "VideoFrameDescriptor.h"
#include "backend/Memory/MemoryTierManager.h"

#include <memory>

// A finished picture (float RGBA in the working space) that the memory manager
// keeps, as a frame. All readers share one descriptor, `live`, while one of
// them holds it. Null while the picture is on its way back from the drive.
inline std::shared_ptr<const VideoFrameDescriptor> storedFrame(TierBlock& block, const QSize& size, std::weak_ptr<const VideoFrameDescriptor>& live) {
    if (auto shared = live.lock()) {
        return shared;
    }
    const TierBlock::Data data = block.tryAcquire();
    if (!data) {
        return nullptr;
    }
    auto frame = std::make_shared<VideoFrameDescriptor>();
    frame->size = size;
    frame->colorState = VideoFrameDescriptor::ColorState::Working;
    frame->pixelLayout = VideoFrameDescriptor::PixelLayout::PackedRgba;
    frame->sampleBits = 32;
    frame->yStride = size.width() * 16;
    frame->planeBlock = data;
    frame->externalPlanes[0] = data->data;
    live = frame;
    return frame;
}
