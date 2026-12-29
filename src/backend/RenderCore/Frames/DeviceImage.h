#pragma once

#include <QImage>
#include <QSize>
#include <QString>

#include <cstdint>

// A picture that already lives in device memory of the shared VulkanContext
// (a 3D render): the viewer and the export read it as it is, without an
// upload, a conversion or a trip through the CPU.
//
// Vulkan-free like FrameBufferAllocator.h, so frame descriptors stay usable
// by decoders and model code: the handles are the 64-bit values of the
// non-dispatchable Vulkan handles (VkImage, VkImageView, VkDevice). Vulkan
// code turns them back with DeviceImageVulkan.h.
//
// Contract:
//  - format RGBA16F or RGBA32F (bitsPerChannel), straight alpha, top row
//    first, usage (at least) SAMPLED | TRANSFER_SRC, layout GENERAL;
//  - complete: the producer waited for its fence and made the writes
//    visible to shader and transfer reads before handing the image out;
//  - read-only for consumers; the image stays valid while a reference
//    exists, and its producer frees it only after the device went idle
//    (submissions still reading it finish first).
class DeviceImage {
public:
    virtual ~DeviceImage() = default;

    virtual std::uint64_t imageHandle() const noexcept = 0;  // VkImage
    virtual std::uint64_t viewHandle() const noexcept = 0;   // VkImageView
    virtual std::uint64_t deviceHandle() const noexcept = 0; // VkDevice it belongs to
    virtual QSize size() const noexcept = 0;
    virtual int bitsPerChannel() const noexcept = 0;          // 16 or 32 (float)
    // Device memory held, for cache budgets.
    virtual std::uint64_t byteSize() const noexcept = 0;
    // The pixels as straight RGBA32F (QImage::Format_RGBA32FPx4) for CPU
    // paths (reference renderer, scopes); read back once on first use and
    // kept. Null with `error` on failure.
    virtual QImage readback(QString* error = nullptr) const = 0;
};
