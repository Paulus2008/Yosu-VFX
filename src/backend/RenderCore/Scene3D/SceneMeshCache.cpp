#include "SceneMeshCache.h"

#include <cstring>

SceneMeshCache::~SceneMeshCache() {
    for (auto& entry : meshes_) {
        gpu_.destroy(entry.second.buffer);
    }
}

std::uint64_t SceneMeshCache::bytesOf(const MeshData& mesh) { return mesh.vertexCount() * (mesh.hasTangents() ? 48U : 32U) + mesh.indices.size() * 4U; }

bool SceneMeshCache::prepare(VkCommandBuffer command, std::uint64_t frame, const std::vector<const MeshData*>& wanted,
                             std::vector<const GpuMesh*>* out, QString* error) {
    struct Upload {
        const MeshData* mesh;
        GpuMesh* gpu;
        VkDeviceSize staging;
    };
    std::vector<Upload> uploads;
    VkDeviceSize stagingBytes = 0;
    // Meshes that were never filled leave the cache again.
    const auto fail = [&] {
        for (const Upload& upload : uploads) {
            bytes_ -= upload.gpu->buffer.size;
            gpu_.destroy(upload.gpu->buffer);
            meshes_.erase(upload.mesh->contentHash);
        }
        out->clear();
        return false;
    };
    out->clear();
    out->reserve(wanted.size());
    for (const MeshData* mesh : wanted) {
        if (!mesh) {
            out->push_back(nullptr);
            continue;
        }
        auto found = meshes_.find(mesh->contentHash);
        if (found == meshes_.end()) {
            GpuMesh gpu;
            const VkDeviceSize vertices = mesh->vertexCount();
            gpu.uploaded = frame;
            gpu.hasTangents = mesh->hasTangents();
            gpu.normals = vertices * 12;
            gpu.uvs = gpu.normals + vertices * 12;
            gpu.tangents = gpu.uvs + vertices * 8;
            gpu.indices = gpu.tangents + (gpu.hasTangents ? vertices * 16 : 0);
            gpu.indexCount = static_cast<std::uint32_t>(mesh->indices.size());
            const VkDeviceSize bytes = gpu.indices + mesh->indices.size() * 4;
            if (!gpu_.createBuffer(bytes,
                                   VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_INDEX_BUFFER_BIT |
                                       VK_BUFFER_USAGE_TRANSFER_DST_BIT | usage_,
                                   VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &gpu.buffer, error)) {
                return fail();
            }
            bytes_ += bytes;
            found = meshes_.emplace(mesh->contentHash, gpu).first;
            uploads.push_back({mesh, &found->second, stagingBytes});
            stagingBytes += (bytes + 15) & ~VkDeviceSize(15);
        }
        found->second.lastUsed = frame;
        out->push_back(&found->second);
    }
    if (uploads.empty()) {
        return true;
    }
    GpuBuffer staging;
    if (!gpu_.createBuffer(stagingBytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, SceneGpu::HostMemory, &staging, error)) {
        return fail();
    }
    for (const Upload& upload : uploads) {
        const MeshData& mesh = *upload.mesh;
        const GpuMesh& gpu = *upload.gpu;
        unsigned char* to = static_cast<unsigned char*>(staging.mapped) + upload.staging;
        // Streams a mesh does not have become zeros (scene3d_mesh.frag).
        const auto stream = [to](VkDeviceSize offset, const std::vector<float>& values, std::size_t bytes) {
            if (values.empty()) {
                std::memset(to + offset, 0, bytes);
            } else {
                std::memcpy(to + offset, values.data(), bytes);
            }
        };
        const std::size_t vertices = mesh.vertexCount();
        stream(0, mesh.positions, vertices * 12);
        stream(gpu.normals, mesh.normals, vertices * 12);
        stream(gpu.uvs, mesh.uvs, vertices * 8);
        if (gpu.hasTangents) {
            stream(gpu.tangents, mesh.tangents, vertices * 16);
        }
        std::memcpy(to + gpu.indices, mesh.indices.data(), mesh.indices.size() * 4);
        const VkBufferCopy region{upload.staging, 0, gpu.buffer.size};
        vkCmdCopyBuffer(command, staging.buffer, gpu.buffer.buffer, 1, &region);
    }
    VkMemoryBarrier barrier{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    barrier.dstAccessMask = usage_ != 0 ? VK_ACCESS_MEMORY_READ_BIT : VK_ACCESS_VERTEX_ATTRIBUTE_READ_BIT | VK_ACCESS_INDEX_READ_BIT;
    vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT, usage_ != 0 ? VK_PIPELINE_STAGE_ALL_COMMANDS_BIT : VK_PIPELINE_STAGE_VERTEX_INPUT_BIT, 0, 1, &barrier, 0,
                         nullptr, 0, nullptr);
    uploads_ += uploads.size();
    gpu_.retire(staging, frame);
    return true;
}

void SceneMeshCache::discard(std::uint64_t frame) {
    for (auto it = meshes_.begin(); it != meshes_.end();) {
        if (it->second.uploaded == frame) {
            bytes_ -= it->second.buffer.size;
            gpu_.retire(it->second.buffer, frame);
            it = meshes_.erase(it);
        } else {
            ++it;
        }
    }
}

void SceneMeshCache::trim(std::uint64_t frame, bool all) {
    while (bytes_ > (all ? 0 : budget_)) {
        auto oldest = meshes_.end();
        for (auto it = meshes_.begin(); it != meshes_.end(); ++it) {
            if (it->second.lastUsed < frame && (oldest == meshes_.end() || it->second.lastUsed < oldest->second.lastUsed)) {
                oldest = it;
            }
        }
        if (oldest == meshes_.end()) {
            return;
        }
        bytes_ -= oldest->second.buffer.size;
        gpu_.retire(oldest->second.buffer, oldest->second.lastUsed);
        meshes_.erase(oldest);
    }
}
