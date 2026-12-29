#pragma once

#include "backend/RenderCore/Scene3D/SceneGpu.h"

#include <cstdint>
#include <vector>

// What compute passes are recorded into.
struct ComputeRecording {
    VkCommandBuffer command = VK_NULL_HANDLE;
    SceneDescriptors* descriptors = nullptr;
    std::uint64_t frame = 0;
    VkImageView blank = VK_NULL_HANDLE; // a small transparent picture
    std::uint64_t finished = 0; // every submission up to this one is done
};

// A buffer or an image as a shader sees it.
struct ComputeBinding {
    VkDescriptorType type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    VkDescriptorBufferInfo buffer{};
    VkDescriptorImageInfo image{};

    static ComputeBinding of(VkBuffer buffer, VkDeviceSize offset = 0, VkDeviceSize size = VK_WHOLE_SIZE) {
        return {VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, {buffer, offset, size}, {}};
    }
    static ComputeBinding of(const GpuBuffer& buffer) { return of(buffer.buffer); }
    static ComputeBinding stored(VkImageView view) { return {VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, {}, {VK_NULL_HANDLE, view, VK_IMAGE_LAYOUT_GENERAL}}; }
    static ComputeBinding sampled(VkSampler sampler, VkImageView view, VkImageLayout layout = VK_IMAGE_LAYOUT_GENERAL) {
        return {VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, {}, {sampler, view, layout}};
    }
};

// The compute shaders of a solver: pipelines are made when first used. Only records.
class ComputePrograms final {
public:
    struct Layout {
        std::vector<VkDescriptorType> bindings; // from binding 0
        std::uint32_t push = 0;                 // bytes
    };
    struct Shader {
        const char* name; // of the compiled file without .spv
        std::size_t layout;
    };
    ComputePrograms(SceneGpu& gpu, std::vector<Layout> layouts, std::vector<Shader> shaders);
    ~ComputePrograms(); // the device is idle
    ComputePrograms(const ComputePrograms&) = delete;
    ComputePrograms& operator=(const ComputePrograms&) = delete;

    bool prepare(std::size_t shader, QString* error);
    bool bind(const ComputeRecording& to, std::size_t layout, const std::vector<ComputeBinding>& bindings, VkDescriptorSet* out, QString* error);
    // Of a prepared shader.
    void dispatch(VkCommandBuffer command, std::size_t shader, VkDescriptorSet set, const void* push, std::uint32_t x, std::uint32_t y = 1, std::uint32_t z = 1);
    void dispatchIndirect(VkCommandBuffer command, std::size_t shader, VkDescriptorSet set, const void* push, VkBuffer arguments, VkDeviceSize offset);

    // Everything before is done, everything after sees it.
    static void barrier(VkCommandBuffer command);

private:
    void set(VkCommandBuffer command, std::size_t shader, VkDescriptorSet set, const void* push);

    struct Made {
        VkDescriptorSetLayout set = VK_NULL_HANDLE;
        VkPipelineLayout layout = VK_NULL_HANDLE;
    };
    bool prepareLayout(std::size_t layout, QString* error);

    SceneGpu& gpu_;
    std::vector<Layout> layouts_;
    std::vector<Shader> shaders_;
    std::vector<Made> made_;
    std::vector<VkPipeline> pipelines_;
};
