#include "SimulationMatter.h"

#include "backend/RenderCore/PathTracing/RayStructures.h"
#include "backend/RenderCore/Volumes/VolumeBricks.h"

#include <algorithm>
#include <cstddef>
#include <cstring>

namespace {

struct TracePush { // Shaders/particle_trace.comp
    std::uint32_t capacity; // of the list
    float first, last, wider;
};
constexpr std::uint32_t Group = 256;

std::vector<ComputePrograms::Layout> layouts() { return {{std::vector<VkDescriptorType>(5, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER), sizeof(TracePush)}}; }

} // namespace

void SimulationMatter::destroy(SceneGpu& gpu) {
    for (Volume& volume : volumes) {
        for (GpuImage* image : {&volume.table, &volume.scalars, &volume.velocityTable, &volume.velocity}) {
            gpu.destroy(*image);
        }
        gpu.destroy(volume.box);
    }
    for (Crowd& crowd : crowds) {
        gpu.destroy(crowd.particles);
        gpu.destroy(crowd.boxes);
    }
}
void SimulationMatter::retire(SceneGpu& gpu, std::uint64_t frame) {
    for (Volume& volume : volumes) {
        for (GpuImage* image : {&volume.table, &volume.scalars, &volume.velocityTable, &volume.velocity}) {
            gpu.retire(*image, frame);
        }
        gpu.retire(volume.box, frame);
    }
    for (Crowd& crowd : crowds) {
        gpu.retire(crowd.particles, frame);
        gpu.retire(crowd.boxes, frame);
    }
}

SimulationMatters::SimulationMatters(SceneGpu& gpu) : gpu_(gpu), programs_(gpu, layouts(), {{"particle_trace.comp", 0}}) {}

SimulationMatters::~SimulationMatters() { gpu_.destroy(counted_); }

bool SimulationMatters::volume(const ComputeRecording& to, const VolumeState& state, const VolumeState& flow, bool moves, SimulationMatter::Volume* out, QString* error) {
    const auto copied = [&](const GpuImage& from, GpuImage* image) {
        GpuImageShape shape;
        shape.format = from.format;
        shape.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
        shape.width = from.width;
        shape.height = from.height;
        shape.depth = from.depth;
        if (!gpu_.createImage(shape, image, error)) {
            return false;
        }
        VolumeBricks::makeReady(to.command, {image->image});
        VkImageCopy all{};
        all.srcSubresource = all.dstSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
        all.extent = {static_cast<std::uint32_t>(from.width), static_cast<std::uint32_t>(from.height), static_cast<std::uint32_t>(from.depth)};
        vkCmdCopyImage(to.command, from.image, VK_IMAGE_LAYOUT_GENERAL, image->image, VK_IMAGE_LAYOUT_GENERAL, 1, &all);
        return true;
    };
    out->grid = state.grid;
    ComputePrograms::barrier(to.command);
    const bool flows = moves && flow.velocity;
    if (!copied(state.table, &out->table) || !copied(state.scalars, &out->scalars) || (flows && !copied(flow.velocity, &out->velocity)) ||
        (flows && !copied(flow.table, &out->velocityTable)) ||
        !gpu_.createBuffer(32, VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &out->box, error)) {
        return false;
    }
    const VkBufferCopy box{offsetof(VolumeBricks::Head, low), 0, 32};
    vkCmdCopyBuffer(to.command, state.bricks.buffer, out->box.buffer, 1, &box);
    ComputePrograms::barrier(to.command);
    return true;
}

bool SimulationMatters::count(const ComputeRecording& to, const ParticleSplats::List& list, QString* error) {
    constexpr VkDeviceSize Bytes = 2 * sizeof(std::uint32_t);
    if (!counted_.buffer && !gpu_.createBuffer(Bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT, SceneGpu::HostMemory, &counted_, error)) {
        return false;
    }
    ComputePrograms::barrier(to.command);
    const VkBufferCopy both{0, 0, Bytes};
    vkCmdCopyBuffer(to.command, list.counters->buffer, counted_.buffer, 1, &both);
    VkMemoryBarrier toHost{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    toHost.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    toHost.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    vkCmdPipelineBarrier(to.command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &toHost, 0, nullptr, 0, nullptr);
    return true;
}
std::uint32_t SimulationMatters::counted() const {
    std::array<std::uint32_t, 2> kinds{};
    std::memcpy(kinds.data(), counted_.mapped, sizeof kinds);
    return kinds[0] + kinds[1];
}

bool SimulationMatters::crowd(const ComputeRecording& to, const ParticleSplats::Scene& scene, const ParticleSplats::List& list, std::uint32_t count, float earliest, float latest, float wider,
                              SimulationMatter::Crowd* out, QString* error) {
    out->count = std::min(count, list.capacity);
    const bool byGpu = gpu_.context().hasRayQueries();
    VkDescriptorSet set = VK_NULL_HANDLE;
    if (!gpu_.createBuffer(static_cast<VkDeviceSize>(out->count) * SimulationMatter::Crowd::ParticleBytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
                           &out->particles, error) ||
        !gpu_.createBuffer(static_cast<VkDeviceSize>(out->count) * SimulationMatter::Crowd::BoxBytes, RayStructures::meshUsage(byGpu) | VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                           VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &out->boxes, error) ||
        !programs_.prepare(0, error) ||
        !programs_.bind(to, 0, {scene.looks, ComputeBinding::of(list.splats->buffer, 0, list.splatBytes()), ComputeBinding::of(*list.counters),
                                ComputeBinding::of(out->particles), ComputeBinding::of(out->boxes)}, &set, error)) {
        return false;
    }
    const TracePush push{list.capacity, earliest, latest, wider};
    ComputePrograms::barrier(to.command);
    programs_.dispatch(to.command, 0, set, &push, (out->count + Group - 1) / Group);
    ComputePrograms::barrier(to.command);
    return true;
}
