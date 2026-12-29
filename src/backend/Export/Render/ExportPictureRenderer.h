#pragma once

#include "VulkanExportRenderer.h"

#include "backend/RenderCore/Scene3D/ScenePictureRenderer.h"

// The pictures of 3D surfaces through the renderer of the export: the same
// decoding, colour stages and effect passes as every other picture. One thread
// at a time.
class ExportPictureRenderer final : public ScenePictureRenderer {
public:
    // `queue`: the one the scene renderer submits to. `framePool`: memory of the
    // decoders the GPU reads in place (may be null).
    ExportPictureRenderer(VulkanContext::Queue queue, std::shared_ptr<VulkanHostFramePool> framePool);

    bool setColor(const ColorTransformRequest& color, QString* error) override;
    std::shared_ptr<const DeviceImage> render(const EffectChain& chain,
                                              const std::vector<std::shared_ptr<const VideoFrameDescriptor>>& media,
                                              bool data, const QSize& fallback, QString* error) override;
    std::shared_ptr<VulkanHostFramePool> frameMemory() const override { return framePool_; }

private:
    VulkanExportRenderer renderer_;
    std::shared_ptr<VulkanHostFramePool> framePool_;
};
