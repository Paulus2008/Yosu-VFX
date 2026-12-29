#pragma once

#include "OutputFormat.h"
#include "backend/RenderCore/Upload/VulkanFrameUploader.h"

#include <memory>

// Turns frames of the viewer into output pictures on the GPU (video_output.comp).
// They arrive in host memory the device reads from: the CPU copies nothing. A few
// pictures of one format; one is used again once nobody holds it. One thread.
class VulkanOutputPacker final {
public:
    static constexpr int Pictures = 8; // the device, the card behind it, the next one

    explicit VulkanOutputPacker(std::shared_ptr<VulkanContext> context);
    ~VulkanOutputPacker();

    // Waits for the GPU. Null with `error`; null without one: every picture is
    // in use. The frame is fitted into the format; without one it is black.
    std::shared_ptr<const OutputPicture> pack(const std::shared_ptr<const GpuVideoFrame>& frame, const std::shared_ptr<const GpuColorPipeline>& colors,
                                              const OutputFormat& format, const OutputTimecode& timecode, QString* error);

private:
    class Impl;
    std::unique_ptr<Impl> impl_;
};
