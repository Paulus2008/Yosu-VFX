#include "SimulationTables.h"

#include <algorithm>
#include <array>
#include <cstring>

bool SimulationTables::uploadSurfaces(const SimulationStep& step, std::uint64_t frame, QString* error) {
    if (surfaces_.buffer && uploaded_ == step.surfaces) {
        return true;
    }
    VkDeviceSize triangles = 0;
    VkDeviceSize distances = 0;
    for (const SurfaceHandle& surface : step.surfaces) {
        triangles += surface->triangles.size() * sizeof(float);
        distances += surface->distance.values.size() * sizeof(float);
    }
    const VkDeviceSize alignment = std::max<VkDeviceSize>(gpu_.context().limits().minStorageBufferOffsetAlignment, 16);
    gpu_.retire(surfaces_, frame);
    uploaded_.clear();
    distances_ = (std::max<VkDeviceSize>(triangles, 48) + alignment - 1) / alignment * alignment;
    if (!gpu_.createBuffer(distances_ + std::max<VkDeviceSize>(distances, 16), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, SceneGpu::HostMemory,
                           &surfaces_, error, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)) {
        return false;
    }
    auto* toTriangles = static_cast<unsigned char*>(surfaces_.mapped);
    auto* toDistances = toTriangles + distances_;
    for (const SurfaceHandle& surface : step.surfaces) {
        const std::size_t t = surface->triangles.size() * sizeof(float);
        const std::size_t d = surface->distance.values.size() * sizeof(float);
        std::memcpy(toTriangles, surface->triangles.data(), t);
        std::memcpy(toDistances, surface->distance.values.data(), d);
        toTriangles += t;
        toDistances += d;
    }
    uploaded_ = step.surfaces;
    return true;
}

bool SimulationTables::upload(const SimulationStep& step, std::uint64_t frame, std::vector<ComputeBinding>* out, QString* error) {
    if (!uploadSurfaces(step, frame, error)) {
        return false;
    }
    struct Table {
        const void* data;
        VkDeviceSize bytes;
        VkDeviceSize least; // an empty one still needs room
    };
    const std::array<Table, 5> tables{{{step.emitters.data(), step.emitters.size() * sizeof(EmitterRecord), sizeof(EmitterRecord)},
                                       {step.forces.data(), step.forces.size() * sizeof(ForceRecord), sizeof(ForceRecord)},
                                       {step.colliders.data(), step.colliders.size() * sizeof(ColliderRecord), sizeof(ColliderRecord)},
                                       {step.sources.data(), step.sources.size() * sizeof(SourceRecord), sizeof(SourceRecord)},
                                       {step.fields.data(), step.fields.size() * sizeof(FieldRecord), sizeof(FieldRecord)}}};
    const VkDeviceSize alignment = std::max<VkDeviceSize>(gpu_.context().limits().minStorageBufferOffsetAlignment, 16);
    VkDeviceSize total = 0;
    std::array<VkDeviceSize, 5> offsets{};
    for (std::size_t i = 0; i < tables.size(); ++i) {
        offsets[i] = total;
        total = (total + std::max(tables[i].bytes, tables[i].least) + alignment - 1) / alignment * alignment;
    }
    GpuBuffer buffer;
    if (!gpu_.createBuffer(total, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, SceneGpu::HostMemory, &buffer, error, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT)) {
        return false;
    }
    out->clear();
    for (std::size_t i = 0; i < tables.size(); ++i) {
        out->push_back(ComputeBinding::of(buffer.buffer, offsets[i], std::max(tables[i].bytes, tables[i].least)));
        if (tables[i].bytes > 0) {
            std::memcpy(static_cast<unsigned char*>(buffer.mapped) + offsets[i], tables[i].data, tables[i].bytes);
        }
    }
    out->push_back(ComputeBinding::of(surfaces_.buffer, 0, distances_));
    out->push_back(ComputeBinding::of(surfaces_.buffer, distances_, surfaces_.size - distances_));
    gpu_.retire(buffer, frame);
    return true;
}
