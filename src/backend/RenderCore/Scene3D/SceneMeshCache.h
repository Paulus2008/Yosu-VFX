#pragma once

#include "SceneGpu.h"

#include "backend/Scene3D/Model/MeshData.h"

#include <unordered_map>
#include <vector>

// A mesh in device memory: one buffer, the streams at fixed offsets.
struct GpuMesh {
    GpuBuffer buffer;
    VkDeviceSize normals = 0;
    VkDeviceSize uvs = 0;
    VkDeviceSize tangents = 0; // hasTangents
    VkDeviceSize indices = 0;
    std::uint32_t indexCount = 0;
    bool hasTangents = false;
    std::uint64_t uploaded = 0; // the frame that filled it
    std::uint64_t lastUsed = 0;
};

// Meshes by content, uploaded once through a staging buffer in the command
// buffer of the frame that needs them first; the ones not used for longest go
// when the budget is passed.
class SceneMeshCache final {
public:
    // `usage`: more than vertices and indices to draw.
    explicit SceneMeshCache(SceneGpu& gpu, VkBufferUsageFlags usage = 0) : gpu_(gpu), usage_(usage) {}
    ~SceneMeshCache();

    bool has(const MeshData& mesh) const { return meshes_.count(mesh.contentHash) > 0; }
    static std::uint64_t bytesOf(const MeshData& mesh); // on the GPU
    // Device meshes of `wanted` (null stays null), in its order. The uploads are
    // recorded into `command` for `frame`.
    bool prepare(VkCommandBuffer command, std::uint64_t frame, const std::vector<const MeshData*>& wanted,
                 std::vector<const GpuMesh*>* out, QString* error);
    // `frame` was never submitted: what it was to fill goes again.
    void discard(std::uint64_t frame);
    // Down to the budget, or to nothing; what `frame` uses stays.
    void trim(std::uint64_t frame, bool all = false);

    void setBudget(std::uint64_t bytes) noexcept { budget_ = bytes; }
    std::uint64_t bytes() const noexcept { return bytes_; }
    std::uint64_t uploads() const noexcept { return uploads_; }
    std::size_t size() const noexcept { return meshes_.size(); }

private:
    SceneGpu& gpu_;
    const VkBufferUsageFlags usage_;
    std::unordered_map<std::uint64_t, GpuMesh> meshes_; // MeshData::contentHash; nodes stay in place
    std::uint64_t bytes_ = 0;
    std::uint64_t budget_ = std::uint64_t(1) << 30;
    std::uint64_t uploads_ = 0;
};
