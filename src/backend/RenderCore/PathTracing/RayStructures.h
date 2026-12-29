#pragma once

#include "backend/RenderCore/Scene3D/SceneGpu.h"
#include "backend/RenderCore/Scene3D/SceneMeshCache.h"
#include "backend/Scene3D/Render/SceneFrameData.h"

#include <cstdint>
#include <unordered_map>
#include <vector>

// The triangles of a draw, or the boxes of a crowd, in the order rays find them. One for
// all draws of the same triangles, whatever they look like and wherever they are.
struct RayShape {
    GpuBuffer buffer; // the structure of the GPU, or nodes and triangles (rays.glsl)
    VkAccelerationStructureKHR structure = VK_NULL_HANDLE;
    VkDeviceAddress address = 0;
    std::uint32_t triangles = 0; // where they begin in words, behind the nodes (of a crowd: their numbers)
    std::uint64_t made = 0;      // the frame that made it
    std::uint64_t lastUsed = 0;
};

// What rays are followed through: a structure for the triangles of every shape, kept
// while there is room, and one over the bodies of a render. Made by the GPU where it
// follows rays itself (VulkanContext::hasRayQueries()), else trees of the CPU (RayTree)
// for a compute shader. Not thread-safe; frames as in SceneGpu.
class RayStructures final {
public:
    struct Request {
        const MeshData* mesh = nullptr;
        const GpuMesh* gpu = nullptr;
        std::uint32_t firstIndex = 0;
        std::uint32_t indices = 0;
    };
    struct Body {
        const RayShape* shape = nullptr;
        std::int32_t tree = 0; // its buffer in the list of meshes
        std::uint32_t draw = 0;
        std::uint32_t mask = 0; // rays.glsl
        bool opaque = true;     // simply there: nobody has to look
        CullingMode culling = CullingMode::DoubleSided; // for the camera, of the triangles as they were made
        Mat4 model;
        Vec3 low; // of the triangles, in their own space
        Vec3 high;
    };
    // All bodies of a render.
    struct World {
        GpuBuffer buffer;
        GpuBuffer bodies; // the GPU builds from it
        VkAccelerationStructureKHR structure = VK_NULL_HANDLE;
        std::uint32_t rows = 0; // where the bodies begin in words; 0: there are none
    };

    RayStructures(SceneGpu& gpu, bool byGpu);
    ~RayStructures(); // the GPU is done
    RayStructures(const RayStructures&) = delete;
    RayStructures& operator=(const RayStructures&) = delete;

    bool isByGpu() const noexcept { return byGpu_; }
    // What SceneMeshCache buffers need for it.
    static VkBufferUsageFlags meshUsage(bool byGpu);

    // Recorded into `command` for `frame`, behind the upload of the meshes.
    bool shapes(VkCommandBuffer command, std::uint64_t frame, const std::vector<Request>& wanted, std::vector<const RayShape*>* out, QString* error);
    // Once what shapes() recorded is done: recorded into the next `command`, that they take only
    // what they need, mostly half of it. The large ones go with settle(), when that is done too.
    bool compact(VkCommandBuffer command, QString* error);
    bool canCompact() const noexcept { return smaller_ != VK_NULL_HANDLE; }
    void settle();
    // Of `count` boxes of six floats; those of no numbers are left out. Where trees are of
    // the CPU, `seen` are the same boxes in memory. Not kept: release() it.
    bool crowd(VkCommandBuffer command, std::uint64_t frame, const GpuBuffer& boxes, std::uint32_t count, const float* seen, RayShape* out, QString* error);
    void release(RayShape* shape);
    bool world(VkCommandBuffer command, std::uint64_t frame, const std::vector<Body>& bodies, World* out, QString* error);
    void release(World* world);
    // `frame` was never submitted.
    void discard(std::uint64_t frame);
    void trim(std::uint64_t frame, bool all = false);

    std::uint64_t bytes() const noexcept { return bytes_; }
    std::uint64_t built() const noexcept { return built_; }

private:
    struct Build {
        VkAccelerationStructureGeometryKHR geometry{};
        VkAccelerationStructureBuildRangeInfoKHR range{};
        VkAccelerationStructureKHR structure = VK_NULL_HANDLE;
        VkDeviceSize scratch = 0;
    };
    VkDeviceAddress addressOf(const GpuBuffer& buffer) const;
    bool createStructure(VkAccelerationStructureTypeKHR type, const VkAccelerationStructureGeometryKHR& geometry, std::uint32_t primitives, GpuBuffer* buffer,
                         VkAccelerationStructureKHR* out, VkDeviceSize* scratch, QString* error);
    bool record(VkCommandBuffer command, std::uint64_t frame, VkAccelerationStructureTypeKHR type, const std::vector<Build>& builds, QString* error);
    bool upload(VkCommandBuffer command, std::uint64_t frame, const std::vector<std::uint32_t>& words, GpuBuffer* out, QString* error);

    void dropSizes();

    static constexpr VkDeviceSize LeastSaved = VkDeviceSize(64) << 10;
    static constexpr std::uint64_t Budget = std::uint64_t(1) << 30;

    SceneGpu& gpu_;
    const bool byGpu_;
    VkDeviceSize scratchAlignment_ = 1;
    PFN_vkCreateAccelerationStructureKHR create_ = nullptr;
    PFN_vkDestroyAccelerationStructureKHR destroy_ = nullptr;
    PFN_vkGetAccelerationStructureBuildSizesKHR sizes_ = nullptr;
    PFN_vkGetAccelerationStructureDeviceAddressKHR address_ = nullptr;
    PFN_vkCmdBuildAccelerationStructuresKHR build_ = nullptr;
    PFN_vkGetBufferDeviceAddress bufferAddress_ = nullptr;
    PFN_vkCmdWriteAccelerationStructuresPropertiesKHR measure_ = nullptr;
    PFN_vkCmdCopyAccelerationStructureKHR copy_ = nullptr;
    VkQueryPool smaller_ = VK_NULL_HANDLE; // the sizes of `fresh_`, the latest
    std::vector<RayShape*> fresh_;
    std::vector<RayShape> large_; // a copy of them is under way
    std::unordered_map<std::uint64_t, RayShape> shapes_; // by content; they stay in place
    std::uint64_t bytes_ = 0;
    std::uint64_t built_ = 0;
};
