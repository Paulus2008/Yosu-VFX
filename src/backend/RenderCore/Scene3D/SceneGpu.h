#pragma once

#include "backend/RenderCore/Device/VulkanContext.h"

#include <QString>

#include <cstdint>
#include <initializer_list>
#include <memory>
#include <vector>

struct GpuBuffer {
    VkBuffer buffer = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkDeviceSize size = 0;
    void* mapped = nullptr; // host-visible ones stay mapped
    std::uint64_t shared = 0; // bytes that may leave the GPU
};

struct GpuImage {
    VkImage image = VK_NULL_HANDLE;
    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkImageView view = VK_NULL_HANDLE; // all levels and layers
    VkFormat format = VK_FORMAT_UNDEFINED;
    int width = 0;
    int height = 0;
    int depth = 1;
    std::uint64_t bytes = 0;
    std::uint64_t shared = 0; // as above

    explicit operator bool() const noexcept { return image != VK_NULL_HANDLE; }
};

struct GpuImageShape {
    VkFormat format = VK_FORMAT_UNDEFINED;
    VkImageUsageFlags usage = 0;
    bool roomy = false; // SceneGpu::Roomy
    std::uint64_t spares = std::uint64_t(2) << 30; // roomy: what has to stay free on the GPU, else it lies in the RAM
    int width = 0;
    int height = 0;
    VkSampleCountFlagBits samples = VK_SAMPLE_COUNT_1_BIT;
    std::uint32_t levels = 1;
    std::uint32_t layers = 0; // 0 = no array
    int depth = 0;            // 0 = flat, else a grid
};

// Buffers and images of the 3D renderer, and when they may go: what a
// submission may still read is retired with the number of the last frame that
// used it and destroyed once that frame is done. Nothing waits for the GPU.
// Not thread-safe (the renderer's mutex).
class SceneGpu final {
public:
    explicit SceneGpu(std::shared_ptr<VulkanContext> context) : context_(std::move(context)), device_(context_->device()) {}
    ~SceneGpu() { collect(UINT64_MAX); } // the renderer has waited
    SceneGpu(const SceneGpu&) = delete;
    SceneGpu& operator=(const SceneGpu&) = delete;

    VulkanContext& context() const noexcept { return *context_; }
    const std::shared_ptr<VulkanContext>& sharedContext() const noexcept { return context_; }
    VkDevice device() const noexcept { return device_; }

    // For what a simulation needs a few times a step: the memory of the GPU while there is
    // plenty, else memory that may move to main memory, which the GPU reaches over the bus. What comes out is the same.
    static constexpr VkMemoryPropertyFlags Roomy = 0;
    // For what a picture needs all the time: Roomy only if the GPU has not got `bytes` left.
    VkMemoryPropertyFlags memoryFor(std::uint64_t bytes) const;
    // What fields that may leave the GPU and those that may not have together.
    std::uint64_t roomForFields() const;
    // Less than a quarter of its memory is free: who holds something only to be faster lets go.
    bool isShort() const;
    std::uint64_t sharedBytes() const noexcept { return sharedBytes_; } // of all so far
    void setFieldsShared(bool always) { alwaysShared_ = always; }       // as if the GPU were full

    std::uint64_t mostForSplats() const noexcept { return mostForSplats_; }
    void setMostForSplats(std::uint64_t bytes) { mostForSplats_ = bytes; } // as if no more were free for the particles of a picture

    static constexpr VkMemoryPropertyFlags HostMemory =
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    bool createBuffer(VkDeviceSize size, VkBufferUsageFlags usage, VkMemoryPropertyFlags memory, GpuBuffer* out,
                      QString* error, VkMemoryPropertyFlags preferred = 0);
    // One the transfer queue uses as well.
    bool createSharedBuffer(VkDeviceSize size, VkBufferUsageFlags usage, VkMemoryPropertyFlags memory, GpuBuffer* out, QString* error);
    bool createImage(const GpuImageShape& shape, GpuImage* out, QString* error);
    bool createView(const GpuImage& image, VkImageViewType type, std::uint32_t level, std::uint32_t levels,
                    std::uint32_t layer, std::uint32_t layers, VkImageView* out, QString* error);
    bool createFramebuffer(VkRenderPass pass, const std::vector<VkImageView>& views, int width, int height,
                           VkFramebuffer* out, QString* error);
    void destroy(GpuBuffer& buffer);
    void destroy(GpuImage& image);

    // `frame`: the last one that uses it.
    void retire(GpuBuffer& buffer, std::uint64_t frame);
    void retire(GpuImage& image, std::uint64_t frame);
    void retire(VkFramebuffer& framebuffer, std::uint64_t frame);
    void retire(VkImageView& view, std::uint64_t frame);
    // Every frame up to `finished` is done.
    void collect(std::uint64_t finished);

    static bool check(VkResult result, const char* operation, QString* error);
    static VkImageAspectFlags aspectOf(VkFormat format);
    bool offers(VkFormat format, VkFormatFeatureFlags features) const;

private:
    bool createBuffer(VkBufferCreateInfo info, VkMemoryPropertyFlags memory, VkMemoryPropertyFlags preferred, GpuBuffer* out, QString* error);
    struct Retired {
        std::uint64_t frame = 0;
        GpuBuffer buffer;
        GpuImage image;
        VkFramebuffer framebuffer = VK_NULL_HANDLE;
        VkImageView view = VK_NULL_HANDLE;
    };
    std::shared_ptr<VulkanContext> context_;
    VkDevice device_;
    std::uint32_t roomyType(const VkMemoryRequirements& requirements, std::uint64_t spares, std::uint64_t* shared);
    // The shared type if it has room for this, UINT32_MAX if not; counts it.
    std::uint32_t takeShared(const VkMemoryRequirements& requirements, std::uint64_t* shared);
    // What has to be on the GPU goes to shared memory as well before a picture fails for want of room.
    VkResult allocate(VkMemoryAllocateInfo info, const VkMemoryRequirements& requirements, bool movable, VkDeviceMemory* memory, std::uint64_t* shared);
    VkResult place(VkMemoryAllocateInfo info, const VkMemoryRequirements& requirements, bool movable, VkDeviceMemory* memory, std::uint64_t* shared);
    void leaveShared(std::uint64_t* bytes);
    std::vector<Retired> retired_;
    std::uint64_t sharedBytes_ = 0;
    bool alwaysShared_ = false;
    std::uint64_t mostForSplats_ = UINT64_MAX;
};

// Descriptor sets that live for one submission.
class SceneDescriptors final {
public:
    struct Picture {
        VkImageView view = VK_NULL_HANDLE;
        VkSampler sampler = VK_NULL_HANDLE;
        VkImageLayout layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    };

    explicit SceneDescriptors(SceneGpu& gpu) : gpu_(gpu) {}
    ~SceneDescriptors();
    SceneDescriptors(const SceneDescriptors&) = delete;
    SceneDescriptors& operator=(const SceneDescriptors&) = delete;

    void reset(); // the submission is done
    // `open`: entries of its last binding, if the layout leaves their number open.
    bool allocate(VkDescriptorSetLayout layout, VkDescriptorSet* out, QString* error, std::uint32_t open = 0);
    // A set of nothing but pictures, from binding 0.
    bool pictures(VkDescriptorSetLayout layout, const std::vector<Picture>& pictures, VkDescriptorSet* out, QString* error);

private:
    SceneGpu& gpu_;
    std::vector<VkDescriptorPool> pools_;
    std::size_t current_ = 0;  // the pool in use
    std::uint32_t taken_ = 0;  // sets out of it, wide ones counted by what they hold
};
