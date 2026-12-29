#pragma once

// Finished export frames from Vulkan device memory into the CUDA surfaces
// NVENC reads: a copy inside the GPU, no way through host memory. Internal to
// backend/Export/Encode: include it only from .cpp files, it pulls in the
// FFmpeg headers.

#include "backend/Export/Format/ExportPixelLayout.h"

#include <QString>

extern "C" {
#include <libavutil/frame.h>
#include <libavutil/pixfmt.h>
}

#include <array>
#include <cstdint>
#include <memory>

class CudaFrameImport final {
public:
    using DeviceId = std::array<std::uint8_t, 16>;

    // For the CUDA device with this UUID (VulkanContext::deviceUuid()); null
    // without such a device or driver.
    static std::unique_ptr<CudaFrameImport> create(const DeviceId& device, const QSize& size,
                                                   AVPixelFormat samples, QString* error);
    ~CudaFrameImport();
    CudaFrameImport(const CudaFrameImport&) = delete;
    CudaFrameImport& operator=(const CudaFrameImport&) = delete;

    // The surfaces, for AVCodecContext::hw_frames_ctx.
    AVBufferRef* frames() const noexcept;
    // A surface with the samples of `planes` (ExportPlanes::sharedMemory);
    // the memory is free again when this returns.
    bool copy(const ExportPlanes& planes, AVFrame* surface, QString* error);

private:
    class Impl;
    explicit CudaFrameImport(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
};
