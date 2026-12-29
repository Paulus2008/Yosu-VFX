#pragma once

#include "backend/RenderCore/Frames/VideoFrameDescriptor.h"
#include "backend/RenderCore/Color/VulkanColorLut.h"
#include "backend/RenderCore/Device/VulkanContext.h"

#include <QImage>
#include <QSize>
#include <QString>

#include <functional>
#include <memory>

class VulkanHostFramePool;

// One converted video frame on the GPU: device-local RGBA image in the
// working precision, in SHADER_READ_ONLY_OPTIMAL layout. Immutable and shared
// by every viewer that shows the same descriptor. The image returns to the
// uploader's pool when the last holder releases it; holders keep it until
// the GPU no longer reads it.
class GpuVideoFrame final {
public:
    ~GpuVideoFrame();
    GpuVideoFrame(const GpuVideoFrame&) = delete;
    GpuVideoFrame& operator=(const GpuVideoFrame&) = delete;

    VkImageView imageView() const noexcept;
    QSize size() const noexcept;
    // The size it is shown in: larger than size() at a reduced viewer
    // resolution (VideoFrameProcessing::shownSize).
    QSize shownSize() const noexcept;
    // Not every device filters 32-bit float images linearly.
    bool linearFilter() const noexcept;
    // True if the working-space effects ran on this frame (compute passes,
    // stage 0 included): the display shader then skips stage 0.
    bool workingSpace() const noexcept;
    // Identity of the source descriptor (its address while the requester
    // holds it), so a viewer can ignore results of older requests.
    const VideoFrameDescriptor* source() const noexcept;
    // The values themselves as RGBA32FPx4, for measuring the viewer against
    // the export; waits for the GPU. Only at the working precision Rgba32F,
    // else null.
    QImage readback(QString* error) const;

    struct Resources;
    explicit GpuVideoFrame(std::unique_ptr<Resources> resources);

private:
    std::unique_ptr<Resources> resources_;
};

// The viewer's colour pipeline on the GPU: both LUT stages (bypassed when no
// transform is set). Stage 0 is also read by the effect passes.
class GpuColorPipeline final {
public:
    ~GpuColorPipeline();
    VkImageView imageView() const noexcept;
    VkSampler sampler() const noexcept;
    // Shaper and bypass parameters of stage 0 (to working) and 1 (to output),
    // pushed to the display shader.
    VulkanColorLut::StageParameters stage(int index) const noexcept;
    // What its output is (ColorPipelineLuts::output).
    const VideoSignal& output() const noexcept;
    float outputPeakNits() const noexcept;

    struct Resources;
    explicit GpuColorPipeline(std::unique_ptr<Resources> resources);

private:
    std::unique_ptr<Resources> resources_;
};

// Moves frame upload and YUV -> RGBA conversion off the GUI thread.
//
// A worker thread copies planes into a ring of persistently mapped staging
// buffers (or binds decoder memory from the host frame pool directly:
// zero-copy), records the compute conversion and submits it on the upload
// queue. While the GPU converts one frame the worker already prepares the
// next one. Results are published after their fence signals.
//
// With working-space effects set (VulkanVideoSettings::setWorkingEffects)
// the worker runs them right after the conversion as compute passes
// (VulkanEffectProcessor): stage 0, then the chain, into float images of at
// least 16 bit. The display shader only applies stage 1 to such frames.
//
// Each distinct descriptor is converted once per effect/LUT state; every viewer asking for it
// gets the same GpuVideoFrame. A newer request of one viewer replaces its
// request that has not started yet (latest wins during playback).
class VulkanFrameUploader final {
public:
    using FrameReady = std::function<void(std::shared_ptr<const GpuVideoFrame>)>;
    using FailureHandler = std::function<void(const QString&)>;

    struct Statistics {
        quint64 conversions = 0;
        quint64 zeroCopyUploads = 0;
        quint64 copiedUploads = 0;
        quint64 sharedRequests = 0;
        quint64 replacedRequests = 0;
        quint64 copiedBytes = 0;
    };

    // The uploader of the shared Vulkan context; created on first use, and anew after a crash of
    // the driver, with the frame memory of the last one.
    static std::shared_ptr<VulkanFrameUploader> shared(QString* error);

    ~VulkanFrameUploader();
    VulkanFrameUploader(const VulkanFrameUploader&) = delete;
    VulkanFrameUploader& operator=(const VulkanFrameUploader&) = delete;

    std::shared_ptr<VulkanContext> context() const;
    // Frame memory for decoders (get_buffer2); see VulkanHostFramePool.
    std::shared_ptr<VulkanHostFramePool> hostFramePool() const;

    // Failures are reported to every registered requester (worker thread).
    int registerRequester(FailureHandler onFailure);
    void unregisterRequester(int requester);

    // `ready` runs on the worker thread, or right away on the calling thread
    // when the frame is already on the GPU.
    void request(int requester, std::shared_ptr<const VideoFrameDescriptor> frame,
                 FrameReady ready);

    // Latest display LUT; null until the worker has uploaded the first one.
    std::shared_ptr<const GpuColorPipeline> colorPipeline() const;

    Statistics statistics() const;
    QString lastError() const;

    class Impl;

private:
    explicit VulkanFrameUploader(std::shared_ptr<Impl> impl);
    std::shared_ptr<Impl> impl_;
};
