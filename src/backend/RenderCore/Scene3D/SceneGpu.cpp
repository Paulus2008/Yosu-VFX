#include "SceneGpu.h"

#include <QLoggingCategory>
#include <QObject>

#include <algorithm>
#include <iterator>

Q_LOGGING_CATEGORY(lcSceneMemory, "fx.scene.memory", QtInfoMsg)

namespace {
constexpr std::uint64_t Large = std::uint64_t(256) << 20; // worth a line
constexpr std::uint64_t Spared = GpuImageShape().spares;  // for pictures, and for fields that have to be on the GPU
}

bool SceneGpu::check(VkResult result, const char* operation, QString* error) {
    if (result == VK_SUCCESS) {
        return true;
    }
    *error = VulkanContext::vkFailure(operation, result);
    return false;
}

VkImageAspectFlags SceneGpu::aspectOf(VkFormat format) {
    switch (format) {
    case VK_FORMAT_D32_SFLOAT:
        return VK_IMAGE_ASPECT_DEPTH_BIT;
    case VK_FORMAT_D32_SFLOAT_S8_UINT:
    case VK_FORMAT_D24_UNORM_S8_UINT:
        return VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT;
    default:
        return VK_IMAGE_ASPECT_COLOR_BIT;
    }
}

bool SceneGpu::offers(VkFormat format, VkFormatFeatureFlags features) const {
    VkFormatProperties properties{};
    vkGetPhysicalDeviceFormatProperties(context_->physicalDevice(), format, &properties);
    return (properties.optimalTilingFeatures & features) == features;
}

std::uint32_t SceneGpu::roomyType(const VkMemoryRequirements& requirements, std::uint64_t spares, std::uint64_t* bytes) {
    const bool full = alwaysShared_ || context_->availableDeviceMemory() < requirements.size + spares;
    const std::uint32_t shared = full ? takeShared(requirements, bytes) : UINT32_MAX;
    return shared != UINT32_MAX ? shared : context_->findMemoryType(requirements.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
}
std::uint32_t SceneGpu::takeShared(const VkMemoryRequirements& requirements, std::uint64_t* bytes) {
    const std::uint32_t shared = context_->sharedMemoryType(requirements.memoryTypeBits);
    if (shared == UINT32_MAX || context_->availableSharedMemory() < requirements.size) {
        return UINT32_MAX;
    }
    sharedBytes_ += requirements.size;
    *bytes = requirements.size;
    context_->countShared(static_cast<std::int64_t>(requirements.size));
    return shared;
}
// Where it was meant to lie, and if there is no room, in the other memory the GPU can use.
VkResult SceneGpu::allocate(VkMemoryAllocateInfo info, const VkMemoryRequirements& requirements, bool movable, VkDeviceMemory* memory, std::uint64_t* shared) {
    const VkResult result = place(info, requirements, movable, memory, shared);
    const auto megabytes = [](std::uint64_t bytes) { return static_cast<unsigned long long>(bytes >> 20); };
    if (result != VK_SUCCESS) {
        qCWarning(lcSceneMemory, "no room for %llu MB (movable: %d); still free: %llu MB of the GPU, %llu MB shared", megabytes(requirements.size), movable ? 1 : 0,
                  megabytes(context_->availableDeviceMemory()), megabytes(context_->availableSharedMemory()));
    } else if (requirements.size >= (*shared > 0 ? Large / 8 : Large)) {
        qCDebug(lcSceneMemory, "%llu MB taken (shared: %d); still free: %llu MB", megabytes(requirements.size), *shared > 0 ? 1 : 0, megabytes(context_->availableDeviceMemory()));
    }
    return result;
}
VkResult SceneGpu::place(VkMemoryAllocateInfo info, const VkMemoryRequirements& requirements, bool movable, VkDeviceMemory* memory, std::uint64_t* shared) {
    const bool leaves = movable && alwaysShared_ && *shared == 0; // for tests
    VkResult result = leaves ? VK_ERROR_OUT_OF_DEVICE_MEMORY : vkAllocateMemory(device_, &info, nullptr, memory);
    if (!movable || (result != VK_ERROR_OUT_OF_DEVICE_MEMORY && result != VK_ERROR_OUT_OF_HOST_MEMORY)) {
        return result;
    }
    if (!leaves) {
        context_->noteRefusal();
    }
    const bool wasShared = *shared > 0;
    if (!wasShared) {
        VkMemoryAllocateInfo other = info;
        other.memoryTypeIndex = takeShared(requirements, shared);
        if (other.memoryTypeIndex != UINT32_MAX) {
            result = vkAllocateMemory(device_, &other, nullptr, memory);
            if (result == VK_SUCCESS) {
                return result;
            }
        }
        if (!leaves) {
            leaveShared(shared);
            return result;
        }
    }
    leaveShared(shared);
    info.memoryTypeIndex = context_->findMemoryType(requirements.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    return info.memoryTypeIndex == UINT32_MAX ? result : vkAllocateMemory(device_, &info, nullptr, memory);
}
void SceneGpu::leaveShared(std::uint64_t* bytes) {
    sharedBytes_ -= *bytes;
    context_->countShared(-static_cast<std::int64_t>(*bytes));
    *bytes = 0;
}
VkMemoryPropertyFlags SceneGpu::memoryFor(std::uint64_t bytes) const {
    return !alwaysShared_ && bytes <= context_->availableDeviceMemory() ? VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT : Roomy;
}
bool SceneGpu::isShort() const { return context_->availableDeviceMemory() < context_->deviceMemory() / 4; }
std::uint64_t SceneGpu::roomForFields() const { return context_->availableDeviceMemory() + context_->availableSharedMemory(); }

bool SceneGpu::createBuffer(VkDeviceSize size, VkBufferUsageFlags usage, VkMemoryPropertyFlags memory, GpuBuffer* out,
                            QString* error, VkMemoryPropertyFlags preferred) {
    VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    info.size = size;
    info.usage = usage;
    info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    return createBuffer(info, memory, preferred, out, error);
}
bool SceneGpu::createSharedBuffer(VkDeviceSize size, VkBufferUsageFlags usage, VkMemoryPropertyFlags memory, GpuBuffer* out, QString* error) {
    VkBufferCreateInfo info{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    info.size = size;
    info.usage = usage;
    context_->shareWithTransfer(&info);
    return createBuffer(info, memory, 0, out, error);
}

bool SceneGpu::createBuffer(VkBufferCreateInfo info, VkMemoryPropertyFlags memory, VkMemoryPropertyFlags preferred, GpuBuffer* out, QString* error) {
    const VkDeviceSize size = info.size;
    if (size >= Large) {
        qCDebug(lcSceneMemory, "a buffer of %llu MB for 0x%x", static_cast<unsigned long long>(size >> 20), info.usage);
    }
    const VkBufferUsageFlags usage = info.usage;
    GpuBuffer buffer;
    if (!check(vkCreateBuffer(device_, &info, nullptr, &buffer.buffer), "vkCreateBuffer", error)) {
        return false;
    }
    VkMemoryRequirements requirements{};
    vkGetBufferMemoryRequirements(device_, buffer.buffer, &requirements);
    VkMemoryAllocateInfo allocate{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    allocate.allocationSize = requirements.size;
    VkMemoryAllocateFlagsInfo flags{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO};
    flags.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;
    allocate.pNext = (usage & VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT) != 0 ? &flags : nullptr;
    allocate.memoryTypeIndex = memory == Roomy ? roomyType(requirements, Spared, &buffer.shared) : context_->findMemoryType(requirements.memoryTypeBits, memory, preferred);
    if (allocate.memoryTypeIndex == UINT32_MAX) {
        *error = QObject::tr("No suitable memory type for a 3D buffer.");
        destroy(buffer);
        return false;
    }
    const bool mapped = (memory & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) != 0;
    const bool movable = memory == Roomy || ((memory & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) != 0 && !mapped);
    if (!check(this->allocate(allocate, requirements, movable, &buffer.memory, &buffer.shared), "vkAllocateMemory", error) ||
        !check(vkBindBufferMemory(device_, buffer.buffer, buffer.memory, 0), "vkBindBufferMemory", error) ||
        (mapped &&
         !check(vkMapMemory(device_, buffer.memory, 0, VK_WHOLE_SIZE, 0, &buffer.mapped), "vkMapMemory", error))) {
        destroy(buffer);
        return false;
    }
    buffer.size = size;
    *out = buffer;
    return true;
}

bool SceneGpu::createImage(const GpuImageShape& shape, GpuImage* out, QString* error) {
    GpuImage image;
    image.format = shape.format;
    image.width = shape.width;
    image.height = shape.height;
    image.depth = std::max(shape.depth, 1);
    VkImageCreateInfo info{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    info.imageType = shape.depth > 0 ? VK_IMAGE_TYPE_3D : VK_IMAGE_TYPE_2D;
    info.format = shape.format;
    info.extent = {static_cast<std::uint32_t>(shape.width), static_cast<std::uint32_t>(shape.height),
                   static_cast<std::uint32_t>(image.depth)};
    info.mipLevels = shape.levels;
    info.arrayLayers = std::max(shape.layers, 1U);
    info.samples = shape.samples;
    info.tiling = VK_IMAGE_TILING_OPTIMAL;
    info.usage = shape.usage;
    info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    info.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (!check(vkCreateImage(device_, &info, nullptr, &image.image), "vkCreateImage", error)) {
        return false;
    }
    VkMemoryRequirements requirements{};
    vkGetImageMemoryRequirements(device_, image.image, &requirements);
    if (requirements.size >= Large) {
        qCDebug(lcSceneMemory, "a picture of %d x %d x %d, format %d, %u levels, %u layers, %d samples", image.width, image.height, image.depth, static_cast<int>(info.format), info.mipLevels,
                info.arrayLayers, static_cast<int>(info.samples));
    }
    VkMemoryAllocateInfo allocate{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    allocate.allocationSize = requirements.size;
    allocate.memoryTypeIndex = shape.roomy ? roomyType(requirements, shape.spares, &image.shared) : context_->findMemoryType(requirements.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (allocate.memoryTypeIndex == UINT32_MAX) {
        *error = QObject::tr("No device-local memory for the 3D render target.");
        destroy(image);
        return false;
    }
    image.bytes = requirements.size;
    if (!check(this->allocate(allocate, requirements, true, &image.memory, &image.shared), "vkAllocateMemory", error) ||
        !check(vkBindImageMemory(device_, image.image, image.memory, 0), "vkBindImageMemory", error) ||
        !createView(image, shape.depth > 0 ? VK_IMAGE_VIEW_TYPE_3D : shape.layers > 0 ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D, 0, shape.levels, 0,
                    std::max(shape.layers, 1U), &image.view, error)) {
        destroy(image);
        return false;
    }
    *out = image;
    return true;
}

bool SceneGpu::createView(const GpuImage& image, VkImageViewType type, std::uint32_t level, std::uint32_t levels,
                          std::uint32_t layer, std::uint32_t layers, VkImageView* out, QString* error) {
    VkImageViewCreateInfo view{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    view.image = image.image;
    view.viewType = type;
    view.format = image.format;
    view.subresourceRange = {aspectOf(image.format), level, levels, layer, layers};
    return check(vkCreateImageView(device_, &view, nullptr, out), "vkCreateImageView", error);
}

bool SceneGpu::createFramebuffer(VkRenderPass pass, const std::vector<VkImageView>& views, int width, int height,
                                 VkFramebuffer* out, QString* error) {
    VkFramebufferCreateInfo info{VK_STRUCTURE_TYPE_FRAMEBUFFER_CREATE_INFO};
    info.renderPass = pass;
    info.attachmentCount = static_cast<std::uint32_t>(views.size());
    info.pAttachments = views.data();
    info.width = static_cast<std::uint32_t>(width);
    info.height = static_cast<std::uint32_t>(height);
    info.layers = 1;
    return check(vkCreateFramebuffer(device_, &info, nullptr, out), "vkCreateFramebuffer", error);
}

void SceneGpu::destroy(GpuBuffer& buffer) {
    if (buffer.buffer) vkDestroyBuffer(device_, buffer.buffer, nullptr);
    if (buffer.memory) vkFreeMemory(device_, buffer.memory, nullptr); // unmaps
    context_->countShared(-static_cast<std::int64_t>(buffer.shared));
    buffer = GpuBuffer{};
}

void SceneGpu::destroy(GpuImage& image) {
    if (image.view) vkDestroyImageView(device_, image.view, nullptr);
    if (image.image) vkDestroyImage(device_, image.image, nullptr);
    if (image.memory) vkFreeMemory(device_, image.memory, nullptr);
    context_->countShared(-static_cast<std::int64_t>(image.shared));
    image = GpuImage{};
}

void SceneGpu::retire(GpuBuffer& buffer, std::uint64_t frame) {
    if (buffer.buffer) {
        retired_.push_back({frame, buffer, {}, VK_NULL_HANDLE, VK_NULL_HANDLE});
        buffer = GpuBuffer{};
    }
}

void SceneGpu::retire(GpuImage& image, std::uint64_t frame) {
    if (image) {
        retired_.push_back({frame, {}, image, VK_NULL_HANDLE, VK_NULL_HANDLE});
        image = GpuImage{};
    }
}

void SceneGpu::retire(VkFramebuffer& framebuffer, std::uint64_t frame) {
    if (framebuffer) {
        retired_.push_back({frame, {}, {}, framebuffer, VK_NULL_HANDLE});
        framebuffer = VK_NULL_HANDLE;
    }
}

void SceneGpu::retire(VkImageView& view, std::uint64_t frame) {
    if (view) {
        retired_.push_back({frame, {}, {}, VK_NULL_HANDLE, view});
        view = VK_NULL_HANDLE;
    }
}

void SceneGpu::collect(std::uint64_t finished) {
    const auto rest = std::partition(retired_.begin(), retired_.end(),
                                     [finished](const Retired& entry) { return entry.frame > finished; });
    // Framebuffers and views before the images they show.
    for (auto it = rest; it != retired_.end(); ++it) {
        if (it->framebuffer) vkDestroyFramebuffer(device_, it->framebuffer, nullptr);
        if (it->view) vkDestroyImageView(device_, it->view, nullptr);
    }
    for (auto it = rest; it != retired_.end(); ++it) {
        destroy(it->buffer);
        destroy(it->image);
    }
    retired_.erase(rest, retired_.end());
}

SceneDescriptors::~SceneDescriptors() {
    for (VkDescriptorPool pool : pools_) {
        vkDestroyDescriptorPool(gpu_.device(), pool, nullptr);
    }
}

void SceneDescriptors::reset() {
    for (VkDescriptorPool pool : pools_) {
        vkResetDescriptorPool(gpu_.device(), pool, 0);
    }
    current_ = 0;
    taken_ = 0;
}

bool SceneDescriptors::allocate(VkDescriptorSetLayout layout, VkDescriptorSet* out, QString* error, std::uint32_t open) {
    // Counted here: Vulkan 1.0 does not allow asking a pool for more than it has.
    // Every pool holds this many of the largest sets.
    constexpr std::uint32_t Sets = 64;
    const std::uint32_t takes = 1 + (open + 7) / 8;
    if (taken_ + takes > Sets) {
        ++current_;
        taken_ = 0;
    }
    if (current_ == pools_.size()) {
        const VkDescriptorPoolSize sizes[] = {{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER, Sets},
                                              {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, Sets * 9},
                                              {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, Sets * 8},
                                              {VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE, Sets * 8},
                                              {VK_DESCRIPTOR_TYPE_SAMPLER, Sets},
                                              {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, Sets * 3}};
        VkDescriptorPoolCreateInfo info{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO};
        info.maxSets = Sets;
        info.poolSizeCount = static_cast<std::uint32_t>(std::size(sizes));
        info.pPoolSizes = sizes;
        VkDescriptorPool pool = VK_NULL_HANDLE;
        if (!SceneGpu::check(vkCreateDescriptorPool(gpu_.device(), &info, nullptr, &pool), "vkCreateDescriptorPool",
                             error)) {
            return false;
        }
        pools_.push_back(pool);
    }
    VkDescriptorSetAllocateInfo info{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO};
    info.descriptorPool = pools_[current_];
    info.descriptorSetCount = 1;
    info.pSetLayouts = &layout;
    VkDescriptorSetVariableDescriptorCountAllocateInfoEXT count{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_VARIABLE_DESCRIPTOR_COUNT_ALLOCATE_INFO_EXT};
    count.descriptorSetCount = 1;
    count.pDescriptorCounts = &open;
    info.pNext = open > 0 ? &count : nullptr;
    if (!SceneGpu::check(vkAllocateDescriptorSets(gpu_.device(), &info, out), "vkAllocateDescriptorSets", error)) {
        return false;
    }
    taken_ += takes;
    return true;
}

bool SceneDescriptors::pictures(VkDescriptorSetLayout layout, const std::vector<Picture>& pictures, VkDescriptorSet* out,
                                QString* error) {
    if (!allocate(layout, out, error)) {
        return false;
    }
    std::vector<VkDescriptorImageInfo> images(pictures.size());
    std::vector<VkWriteDescriptorSet> writes(pictures.size());
    for (std::size_t i = 0; i < pictures.size(); ++i) {
        images[i] = {pictures[i].sampler, pictures[i].view, pictures[i].layout};
        writes[i] = VkWriteDescriptorSet{VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET};
        writes[i].dstSet = *out;
        writes[i].dstBinding = static_cast<std::uint32_t>(i);
        writes[i].descriptorCount = 1;
        writes[i].descriptorType = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
        writes[i].pImageInfo = &images[i];
    }
    vkUpdateDescriptorSets(gpu_.device(), static_cast<std::uint32_t>(writes.size()), writes.data(), 0, nullptr);
    return true;
}
