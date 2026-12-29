#include "SceneTextureCache.h"

#include "backend/RenderCore/Frames/DeviceImageVulkan.h"

#include <QObject>

#include <algorithm>

namespace {

// The whole of `image`, levels `level`.. `level + levels`, into another layout.
void changeLayout(VkCommandBuffer command, VkImage image, std::uint32_t level, std::uint32_t levels, VkImageLayout from,
                  VkImageLayout to, VkAccessFlags written, VkAccessFlags read, VkPipelineStageFlags before,
                  VkPipelineStageFlags after) {
    VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    barrier.srcAccessMask = written;
    barrier.dstAccessMask = read;
    barrier.oldLayout = from;
    barrier.newLayout = to;
    barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = image;
    barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, level, levels, 0, 1};
    vkCmdPipelineBarrier(command, before, after, 0, 0, nullptr, 0, nullptr, 1, &barrier);
}

constexpr VkPipelineStageFlags Shaders = VK_PIPELINE_STAGE_VERTEX_SHADER_BIT | VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT;
constexpr VkPipelineStageFlags Transfer = VK_PIPELINE_STAGE_TRANSFER_BIT;

// Whoever submits work that reads it holds it until that is done.
class FinishedTexture final : public DeviceImage {
public:
    FinishedTexture(std::shared_ptr<VulkanContext> context, const GpuImage& image) : context_(std::move(context)), image_(image) {}
    ~FinishedTexture() override {
        vkDestroyImageView(context_->device(), image_.view, nullptr);
        vkDestroyImage(context_->device(), image_.image, nullptr);
        vkFreeMemory(context_->device(), image_.memory, nullptr);
        context_->countShared(-static_cast<std::int64_t>(image_.shared));
    }
    FinishedTexture(const FinishedTexture&) = delete;
    FinishedTexture& operator=(const FinishedTexture&) = delete;

    std::uint64_t imageHandle() const noexcept override { return DeviceImageVulkan::toValue(image_.image); }
    std::uint64_t viewHandle() const noexcept override { return DeviceImageVulkan::toValue(image_.view); }
    std::uint64_t deviceHandle() const noexcept override { return DeviceImageVulkan::deviceValue(context_->device()); }
    QSize size() const noexcept override { return {image_.width, image_.height}; }
    int bitsPerChannel() const noexcept override { return 8; }
    std::uint64_t byteSize() const noexcept override { return image_.bytes; }
    QImage readback(QString* error) const override {
        if (error) {
            *error = QObject::tr("The picture of a 3D surface stays on the GPU.");
        }
        return {};
    }

private:
    std::shared_ptr<VulkanContext> context_;
    GpuImage image_;
};

} // namespace

SceneTextureCache::~SceneTextureCache() {
    for (Entry& entry : entries_) {
        if (entry.framebuffer) vkDestroyFramebuffer(gpu_.device(), entry.framebuffer, nullptr);
        if (entry.first) vkDestroyImageView(gpu_.device(), entry.first, nullptr);
        gpu_.destroy(entry.image);
    }
    for (GpuImage& image : blanks_) {
        gpu_.destroy(image);
    }
}

bool SceneTextureCache::prepareBlanks(VkCommandBuffer command, std::uint64_t frame, QString* error) {
    if (blanksMade_ != 0) {
        return true;
    }
    for (int i = 0; i < 2; ++i) {
        GpuImageShape shape;
        shape.format = VK_FORMAT_R16G16B16A16_SFLOAT;
        shape.width = shape.height = 1;
        shape.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        if (!blanks_[i] && !gpu_.createImage(shape, &blanks_[i], error)) {
            return false;
        }
        const float level = i == 0 ? 1.0F : 0.0F;
        const VkClearColorValue color{{level, level, level, level}};
        const VkImageSubresourceRange all{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        changeLayout(command, blanks_[i].image, 0, 1, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0,
                     VK_ACCESS_TRANSFER_WRITE_BIT, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, Transfer);
        vkCmdClearColorImage(command, blanks_[i].image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &color, 1, &all);
        changeLayout(command, blanks_[i].image, 0, 1, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                     VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_SHADER_READ_BIT,
                     Transfer, Shaders);
    }
    blanksMade_ = frame;
    return true;
}

bool SceneTextureCache::prepare(VkCommandBuffer command, SceneDescriptors& descriptors, std::uint64_t frame,
                                const ScenePicture& picture, bool precise, VkImageView* out, QString* error) {
    if (!picture.image || picture.image->size().isEmpty()) {
        *out = transparent();
        return true;
    }
    if (picture.texture) {
        *out = DeviceImageVulkan::view(*picture.image);
        return true;
    }
    const auto known = std::find_if(entries_.begin(), entries_.end(), [&](const Entry& entry) {
        return entry.identity == picture.identity && entry.precise == precise && entry.data == picture.data;
    });
    if (known != entries_.end()) {
        known->lastUsed = frame;
        *out = known->image.view;
        return true;
    }
    const int width = picture.image->size().width();
    const int height = picture.image->size().height();
    const auto idle = std::find_if(entries_.begin(), entries_.end(), [&](const Entry& entry) {
        return entry.lastUsed + IdleFrames < frame && entry.precise == precise && entry.image.width == width &&
               entry.image.height == height;
    });
    Entry* entry = nullptr;
    if (idle != entries_.end()) {
        entry = &*idle;
    } else {
        Entry made;
        constexpr VkFormatFeatureFlags Needed = VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
        const VkFormat format = precise && gpu_.offers(VK_FORMAT_R32G32B32A32_SFLOAT, Needed) ? VK_FORMAT_R32G32B32A32_SFLOAT : VK_FORMAT_R16G16B16A16_SFLOAT;
        if (!create(width, height, precise, format, &made, error)) {
            return false;
        }
        bytes_ += made.image.bytes;
        entries_.push_back(made);
        entry = &entries_.back();
    }
    entry->identity = picture.identity;
    entry->data = picture.data;
    entry->filled = entry->lastUsed = frame;
    if (!fill(command, descriptors, *entry, picture, error)) {
        return false; // the frame is discarded
    }
    ++builds_;
    *out = entry->image.view;
    return true;
}

bool SceneTextureCache::finished(VkCommandBuffer command, SceneDescriptors& descriptors, std::uint64_t frame, const ScenePicture& picture,
                                 std::shared_ptr<const DeviceImage>* out, QString* error) {
    Entry entry;
    // Colours are stored as sRGB does, dark ones finer than bright ones.
    if (!create(picture.image->size().width(), picture.image->size().height(), false, picture.data ? VK_FORMAT_R8G8B8A8_UNORM : VK_FORMAT_R8G8B8A8_SRGB, &entry, error, true)) {
        return false;
    }
    const auto made = std::make_shared<const FinishedTexture>(gpu_.sharedContext(), entry.image);
    const bool filled = fill(command, descriptors, entry, picture, error);
    gpu_.retire(entry.framebuffer, frame);
    gpu_.retire(entry.first, frame);
    if (filled) {
        ++builds_;
        *out = made;
    }
    return filled;
}

bool SceneTextureCache::create(int width, int height, bool precise, VkFormat format, Entry* out, QString* error, bool lasts) {
    GpuImageShape shape;
    // Of all that fills a GPU textures miss it least: they never change, and little of each
    // is read for a picture. They may have about a third of it, the others lie in the RAM.
    shape.roomy = lasts;
    shape.spares = gpu_.context().deviceMemory() / 8 * 5;
    shape.format = format;
    shape.width = width;
    shape.height = height;
    shape.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
                  VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    // A mean of depths is no depth: such maps have no smaller levels.
    for (int size = precise ? 1 : std::max(width, height); size > 1; size /= 2) {
        ++shape.levels;
    }
    Entry entry;
    entry.precise = precise;
    entry.levels = shape.levels;
    const VkRenderPass pass =
        pipelines_.renderPass({ScenePass::Texture, shape.format, VK_SAMPLE_COUNT_1_BIT, 0}, error);
    if (!pass || !gpu_.createImage(shape, &entry.image, error)) {
        return false;
    }
    if (!gpu_.createView(entry.image, VK_IMAGE_VIEW_TYPE_2D, 0, 1, 0, 1, &entry.first, error) ||
        !gpu_.createFramebuffer(pass, {entry.first}, width, height, &entry.framebuffer, error)) {
        if (entry.first) vkDestroyImageView(gpu_.device(), entry.first, nullptr);
        gpu_.destroy(entry.image);
        return false;
    }
    *out = entry;
    return true;
}

bool SceneTextureCache::fill(VkCommandBuffer command, SceneDescriptors& descriptors, const Entry& entry,
                             const ScenePicture& picture, QString* error) {
    const ScenePassKey pass{ScenePass::Texture, entry.image.format, VK_SAMPLE_COUNT_1_BIT, 0};
    const VkPipeline pipeline = pipelines_.pipeline(
        {picture.data ? SceneProgram::Numbers : SceneProgram::Colour, pass, CullingMode::DoubleSided, false}, error);
    const SceneDescriptors::Picture source{DeviceImageVulkan::view(*picture.image), pipelines_.nearest(),
                                           VK_IMAGE_LAYOUT_GENERAL};
    VkDescriptorSet set = VK_NULL_HANDLE;
    if (!pipeline || !descriptors.pictures(pipelines_.screenSet(), {source}, &set, error)) {
        return false;
    }
    const int width = entry.image.width;
    const int height = entry.image.height;
    VkRenderPassBeginInfo begin{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO};
    begin.renderPass = pipelines_.renderPass(pass, error);
    begin.framebuffer = entry.framebuffer;
    begin.renderArea.extent = {static_cast<std::uint32_t>(width), static_cast<std::uint32_t>(height)};
    const VkViewport viewport{0.0F, 0.0F, static_cast<float>(width), static_cast<float>(height), 0.0F, 1.0F};
    vkCmdBeginRenderPass(command, &begin, VK_SUBPASS_CONTENTS_INLINE);
    vkCmdSetViewport(command, 0, 1, &viewport);
    vkCmdSetScissor(command, 0, 1, &begin.renderArea);
    vkCmdBindPipeline(command, VK_PIPELINE_BIND_POINT_GRAPHICS, pipeline);
    vkCmdBindDescriptorSets(command, VK_PIPELINE_BIND_POINT_GRAPHICS, pipelines_.screenLayout(), 0, 1, &set, 0, nullptr);
    vkCmdDraw(command, 3, 1, 0, 0);
    vkCmdEndRenderPass(command); // the first level is a transfer source now

    const VkImage image = entry.image.image;
    VkOffset3D size{width, height, 1};
    for (std::uint32_t level = 1; level < entry.levels; ++level) {
        const VkOffset3D half{std::max(size.x / 2, 1), std::max(size.y / 2, 1), 1};
        changeLayout(command, image, level, 1, VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0,
                     VK_ACCESS_TRANSFER_WRITE_BIT, Shaders | Transfer, Transfer);
        VkImageBlit blit{};
        blit.srcSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, level - 1, 0, 1};
        blit.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, level, 0, 1};
        blit.srcOffsets[1] = size;
        blit.dstOffsets[1] = half;
        vkCmdBlitImage(command, image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                       1, &blit, VK_FILTER_LINEAR);
        changeLayout(command, image, level, 1, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                     VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT, Transfer, Transfer);
        size = half;
    }
    changeLayout(command, image, 0, entry.levels, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                 VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL, VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT | VK_ACCESS_TRANSFER_WRITE_BIT,
                 VK_ACCESS_SHADER_READ_BIT, VK_PIPELINE_STAGE_COLOR_ATTACHMENT_OUTPUT_BIT | Transfer, Shaders);
    return true;
}

void SceneTextureCache::release(std::size_t index) {
    Entry entry = entries_[index];
    entries_.erase(entries_.begin() + static_cast<std::ptrdiff_t>(index));
    bytes_ -= entry.image.bytes;
    gpu_.retire(entry.framebuffer, entry.lastUsed);
    gpu_.retire(entry.first, entry.lastUsed);
    gpu_.retire(entry.image, entry.lastUsed);
}

void SceneTextureCache::discard(std::uint64_t frame) {
    for (std::size_t i = entries_.size(); i-- > 0;) {
        if (entries_[i].filled == frame) {
            release(i);
        }
    }
    if (blanksMade_ == frame) {
        blanksMade_ = 0;
    }
}

std::uint64_t SceneTextureCache::budget() const {
    // A third of what the GPU has left for us, with what is held already.
    const std::uint64_t share = (gpu_.context().availableDeviceMemory() + bytes_) / 3;
    return std::clamp(share, std::uint64_t(128) << 20, std::uint64_t(4) << 30);
}

void SceneTextureCache::trim(std::uint64_t frame, bool all) {
    if (!all && bytes_ < (std::uint64_t(128) << 20)) {
        return;
    }
    const std::uint64_t most = all ? 0 : budget();
    while (bytes_ > most) {
        const auto oldest = std::min_element(entries_.begin(), entries_.end(), [](const Entry& a, const Entry& b) {
            return a.lastUsed < b.lastUsed;
        });
        if (oldest == entries_.end() || oldest->lastUsed >= frame) {
            return;
        }
        release(static_cast<std::size_t>(oldest - entries_.begin()));
    }
}
