#include "ExportPictureRenderer.h"

ExportPictureRenderer::ExportPictureRenderer(VulkanContext::Queue queue, std::shared_ptr<VulkanHostFramePool> framePool)
    : renderer_(queue), framePool_(std::move(framePool)) {}

bool ExportPictureRenderer::setColor(const ColorTransformRequest& color, QString* error) {
    ExportRenderSettings settings;
    settings.outputSize = QSize(1, 1); // nothing leaves the device
    settings.outputBits = 32;
    settings.outputs = 1;
    settings.framePool = framePool_;
    return renderer_.configure(std::move(settings), color, error);
}

std::shared_ptr<const DeviceImage> ExportPictureRenderer::render(
    const EffectChain& chain, const std::vector<std::shared_ptr<const VideoFrameDescriptor>>& media, bool data,
    const QSize& fallback, QString* error) {
    std::vector<ExportFrameSource> sources;
    sources.reserve(media.size());
    for (const std::shared_ptr<const VideoFrameDescriptor>& picture : media) {
        sources.push_back({picture, {}, data});
    }
    return renderer_.renderPicture(sources, chain, fallback, error);
}
