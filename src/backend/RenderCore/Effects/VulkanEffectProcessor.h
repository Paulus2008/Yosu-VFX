#pragma once

#include "VulkanMaskCache.h"
#include "backend/RenderCore/Color/VulkanColorLut.h"
#include "backend/RenderCore/Device/VulkanContext.h"

#include "backend/Effects/Stack/EffectChain.h"
#include "backend/Effects/Composition/FrameComposition.h"

#include <QSize>
#include <QString>

#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

// Runs a FrameComposition as compute passes (Shaders/working_effects.comp) on
// the shared device; used by the viewer's upload worker and by the export
// renderer. CompositionProgram lists the dispatches, CompositionPlan says
// which image holds what and splits the picture into tiles when the images
// would not fit into the memory budget. Masks that do not change are kept in
// VRAM across frames (VulkanMaskCache; not with tiles).
//
// The processor only records commands. The caller owns the images, the
// command buffer and its submission, and keeps a Frame alive until the GPU
// has finished with it. A Frame grows on demand (descriptor sets and
// parameter memory), so neither passes nor parameters are limited.
class VulkanEffectProcessor final {
public:
    enum class Format { Rgba16F, Rgba32F };

    struct Image {
        VkImage image = VK_NULL_HANDLE;
        VkImageView view = VK_NULL_HANDLE;
    };

    // Viewer stage 0 (input -> working) as the first pass: the shaped LUT of
    // the display pipeline (VulkanColorLut, lower depth half).
    struct ToWorking {
        VkImageView lut = VK_NULL_HANDLE;
        VkSampler sampler = VK_NULL_HANDLE;
        VulkanColorLut::StageParameters stage;
    };

    // Descriptor sets and parameter memory of one submission. Several
    // record calls may share it; reset() makes it reusable once that
    // submission has completed.
    class Frame;

    // One input picture of a composition: GENERAL layout, sampled-capable;
    // `toWorking` (viewer) converts it to the working space first.
    // `media`: the pictures of the layer chain's media slots
    // (EffectChain::media(), kernel MediaSource), same rules; a missing or
    // empty slot renders transparent. Tables (EffectMediaRequest::isTable)
    // need none: the processor keeps them in VRAM by itself.
    struct Layer {
        VkImageView view = VK_NULL_HANDLE;
        QSize size;
        const ToWorking* toWorking = nullptr;
        std::vector<Layer> media;
    };
    // Supplies a storage + sampled image of the recording's format (any
    // size, any layout; the processor moves it to GENERAL). The caller owns
    // it and keeps it until the submission has completed.
    using AcquireImage = std::function<bool(const QSize& size, Image* image, QString* error)>;
    struct Result {
        Image image;
        QSize size;
        // False: nothing was recorded; the primary layer is the result.
        bool written = false;
    };

    static std::unique_ptr<VulkanEffectProcessor> create(std::shared_ptr<VulkanContext> context,
                                                         QString* error);
    ~VulkanEffectProcessor();
    VulkanEffectProcessor(const VulkanEffectProcessor&) = delete;
    VulkanEffectProcessor& operator=(const VulkanEffectProcessor&) = delete;

    std::unique_ptr<Frame> createFrame(QString* error);

    // Records a whole FrameComposition (FrameComposition.h): per layer the
    // effects, the grade on top and the fades, fit into the canvas,
    // transition mix and timeline effects. `memoryBudget`: bytes the images
    // from `acquire` may take together.
    // `secondary` is used only with composition.hasSecondary. Intermediate
    // images come from `acquire` and are reused within the recording. Ends
    // with the result visible to later compute/transfer/fragment reads.
    bool recordComposition(VkCommandBuffer command, Frame& frame,
                           const FrameComposition& composition, const Layer& primary,
                           const Layer* secondary, const AcquireImage& acquire, Format format,
                           std::uint64_t memoryBudget, Result* result, QString* error);
    // The commands recorded with `frame` since its last reset never ran:
    // masks they should have rendered are forgotten.
    void discard(Frame& frame);
    VulkanMaskCache::Statistics cacheStatistics() const;

private:
    class Impl;
    explicit VulkanEffectProcessor(std::unique_ptr<Impl> impl);
    std::unique_ptr<Impl> impl_;
};

// Out of line so callers can hold it by unique_ptr without the Vulkan details.
class VulkanEffectProcessor::Frame final {
public:
    ~Frame();
    Frame(const Frame&) = delete;
    Frame& operator=(const Frame&) = delete;

    // Makes all sets and parameter memory reusable (the GPU is done).
    void reset() noexcept;

    struct Resources;
    explicit Frame(std::unique_ptr<Resources> resources);
    Resources& resources() noexcept { return *resources_; }

private:
    std::unique_ptr<Resources> resources_;
};
