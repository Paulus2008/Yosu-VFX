#include "VideoConvertSetup.h"

#include <cstddef>
#include <cstring>

namespace VideoConvert {

PlaneOffsets packedOffsets(const VideoFrameDescriptor& frame) {
    return {0, frame.uOffset, frame.vOffset, frame.alphaPlane ? frame.aOffset : -1};
}

PlaneOffsets blockOffsets(const VideoFrameDescriptor& frame) {
    const std::uint8_t* base = frame.planeBlock->data;
    if (!frame.isYuv()) {
        return {static_cast<int>(frame.externalPlanes[0] - base), 0, 0, -1};
    }
    return {static_cast<int>(frame.externalPlanes[0] - base),
            static_cast<int>(frame.externalPlanes[1] - base),
            static_cast<int>(frame.externalPlanes[2] - base),
            frame.alphaPlane ? static_cast<int>(frame.alphaPlane - base) : -1};
}

void copyPlanes(const VideoFrameDescriptor& frame, char* destination) {
    if (!frame.planeData.isEmpty()) {
        std::memcpy(destination, frame.planeData.constData(),
                    static_cast<std::size_t>(frame.planeData.size()));
        return;
    }
    const auto copy = [destination](int offset, const std::uint8_t* plane, int stride, int rows) {
        std::memcpy(destination + offset, plane,
                    static_cast<std::size_t>(stride) * static_cast<std::size_t>(rows));
    };
    copy(0, frame.externalPlanes[0], frame.yStride, frame.size.height());
    if (!frame.isYuv()) {
        return;
    }
    if (frame.interleavedChroma()) {
        // One plane holds both; it starts at whichever sample comes first.
        const bool uFirst = frame.uOffset < frame.vOffset;
        copy(uFirst ? frame.uOffset : frame.vOffset, frame.externalPlanes[uFirst ? 1 : 2],
             frame.uStride, frame.chromaHeight());
    } else {
        copy(frame.uOffset, frame.externalPlanes[1], frame.uStride, frame.chromaHeight());
        copy(frame.vOffset, frame.externalPlanes[2], frame.vStride, frame.chromaHeight());
    }
    if (frame.alphaPlane) {
        copy(frame.aOffset, frame.alphaPlane, frame.aStride, frame.size.height());
    }
}

PushConstants pushConstants(const VideoFrameDescriptor& frame, const PlaneOffsets& offsets) {
    const QSize outputSize = frame.outputSize();
    return {frame.size.width(), frame.size.height(),
            frame.yStride, frame.uStride, frame.vStride, frame.aStride,
            offsets.y, offsets.u, offsets.v, offsets.a,
            static_cast<int>(frame.pixelLayout), // the shader's `format`
            frame.colorSpace, frame.fullRange ? 1 : 0,
            outputSize.width(), outputSize.height(),
            frame.rotationDegrees, frame.bottomToTop ? 1 : 0,
            frame.sampleBits, frame.sampleShift,
            frame.chromaShiftX, frame.chromaShiftY, frame.chromaStep,
            frame.conversionScale()};
}

} // namespace VideoConvert
