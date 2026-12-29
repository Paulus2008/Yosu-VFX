#pragma once

#include "backend/RenderCore/Frames/VideoFrameDescriptor.h"

#include <array>

// Parameters of the decoded frame -> RGBA compute shader (video_convert.comp).
// Shared by the viewer upload worker and the export renderer, so both convert
// a decoded frame with exactly the same matrix, range and chroma siting.
namespace VideoConvert {

constexpr int PushConstantInts = 23;
using PushConstants = std::array<int, PushConstantInts>;

// Byte offsets of the planes in the buffer the shader reads; a = -1 means
// opaque (no alpha plane).
struct PlaneOffsets {
    int y = 0;
    int u = 0;
    int v = 0;
    int a = -1;
};

// Offsets in the packed copy written by copyPlanes().
PlaneOffsets packedOffsets(const VideoFrameDescriptor& frame);

// Offsets of planes that lie in frame.planeBlock (zero-copy).
PlaneOffsets blockOffsets(const VideoFrameDescriptor& frame);

// Copies the planes into one buffer of frame.uploadSizeBytes() bytes, at
// packedOffsets().
void copyPlanes(const VideoFrameDescriptor& frame, char* destination);

PushConstants pushConstants(const VideoFrameDescriptor& frame, const PlaneOffsets& offsets);

} // namespace VideoConvert
