#pragma once

#include "backend/RenderCore/Scene3D/SceneGpu.h"

#include <array>
#include <cstdint>
#include <vector>

// The programs of the path tracer, made when they are first needed, and the descriptor
// sets of one job. For the thread that traces.
class PathPipelines final {
public:
    enum class Program {
        Trace,   // samples of a part of the picture, of meshes alone
        TraceMatter, // with particles and smoke; what is bound for Trace
        Sky,     // how bright the environment is where
        Relief,  // the points of a card its depth map moves
        Most,    // what may be in each brick of a volume
        Start,   // light without the colours of the surfaces
        Smooth,  // one a-trous step
        Show,    // the picture, 16 bit
        ShowFloat, // and 32 bit
        Count
    };
    // What a program reads and writes, by binding.
    struct Resource {
        VkDescriptorType type = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
        VkDescriptorBufferInfo buffer{};
        VkDescriptorImageInfo image{};
        VkAccelerationStructureKHR structure = VK_NULL_HANDLE;

        static Resource storage(VkBuffer buffer, VkDeviceSize offset = 0, VkDeviceSize range = VK_WHOLE_SIZE);
        static Resource uniform(VkBuffer buffer, VkDeviceSize offset, VkDeviceSize range);
        static Resource sampled(VkImageView view, VkSampler sampler, VkImageLayout layout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
        static Resource sampler(VkSampler sampler);
        static Resource written(VkImageView view);
        static Resource world(VkAccelerationStructureKHR structure);
    };
    // Sets 1 and 2 of Trace (Shaders/PathTracing/blocks.glsl).
    struct Lists {
        VkDescriptorSet buffers = VK_NULL_HANDLE;
        VkDescriptorSet pictures = VK_NULL_HANDLE;
    };

    // Of all volumes together, in set 3 of Trace.
    static constexpr std::uint32_t MostFields = 320;

    PathPipelines(SceneGpu& gpu, bool byGpu) : gpu_(gpu), byGpu_(byGpu) {}
    ~PathPipelines();
    PathPipelines(const PathPipelines&) = delete;
    PathPipelines& operator=(const PathPipelines&) = delete;

    bool initialize(QString* error);
    std::uint32_t mostBuffers() const noexcept { return mostBuffers_; }
    std::uint32_t mostPictures() const noexcept { return mostPictures_; }

    // Set 0 of `program`; they live until drop().
    bool bind(Program program, const std::vector<Resource>& resources, VkDescriptorSet* out, QString* error);
    bool lists(const std::vector<VkBuffer>& buffers, const std::vector<VkImageView>& pictures, Lists* out, QString* error);
    // Set 3 of Trace: volumes, crowds, and `fields` (GENERAL) of the volumes.
    bool matter(const Resource& volumes, const Resource& crowds, VkSampler sampler, const std::vector<VkImageView>& fields, VkDescriptorSet* out, QString* error);
    void drop();

    bool run(VkCommandBuffer command, Program program, const std::vector<VkDescriptorSet>& sets, const void* push, std::uint32_t pushBytes, std::uint32_t x,
             std::uint32_t y, QString* error, std::uint32_t z = 1);

private:
    struct Shape;
    static bool traces(Program program) { return program == Program::Trace || program == Program::TraceMatter; }
    static const Shape& shapeOf(Program program);
    bool layout(const std::vector<VkDescriptorSetLayoutBinding>& bindings, bool open, VkDescriptorSetLayout* out, QString* error);
    bool pool(const std::vector<VkDescriptorPoolSize>& sizes, VkDescriptorPool* out, QString* error);
    VkPipeline pipeline(Program program, QString* error);

    static constexpr auto Programs = static_cast<std::size_t>(Program::Count);

    SceneGpu& gpu_;
    const bool byGpu_;
    std::uint32_t mostBuffers_ = 0;
    std::uint32_t mostPictures_ = 0;
    std::array<VkDescriptorSetLayout, Programs> sets_{};
    std::array<VkPipelineLayout, Programs> layouts_{};
    std::array<VkPipeline, Programs> pipelines_{};
    VkDescriptorSetLayout bufferSet_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout pictureSet_ = VK_NULL_HANDLE;
    VkDescriptorSetLayout matterSet_ = VK_NULL_HANDLE;
    std::vector<VkDescriptorPool> pools_;
};
