#include "BodyProbe.h"

#include <algorithm>
#include <cstring>

namespace {
enum Program : std::size_t { Air, Liquid, Grains, Springs };
constexpr std::uint32_t Group = 16; // local_size_x

struct BodyRow { // std430
    float turn[4];
    float centre[4];
    float extent[4];
};
static_assert(sizeof(BodyRow) == 48, "std430 layout of Body");

BodyRow rowOf(const RigidLayout& layout, std::size_t body, const RigidMotion& motion) {
    const RigidLayout::Body& of = layout.bodies[body];
    const RigidSolid& solid = *layout.solids[static_cast<std::size_t>(of.solid)];
    Vec3 low{1e30F, 1e30F, 1e30F};
    Vec3 high{-1e30F, -1e30F, -1e30F};
    for (std::int32_t i = 0; i < of.count; ++i) {
        const RigidSolid::Piece& piece = solid.pieces[static_cast<std::size_t>(layout.pieces[static_cast<std::size_t>(of.first + i)])];
        low = {std::min(low.x, piece.low.x), std::min(low.y, piece.low.y), std::min(low.z, piece.low.z)};
        high = {std::max(high.x, piece.high.x), std::max(high.y, piece.high.y), std::max(high.z, piece.high.z)};
    }
    const Vec3 middle = transformPoint(motion.place(), (low + high) * 0.5F);
    const Vec3 half = (high - low) * 0.5F;
    BodyRow row{};
    std::copy(motion.rotation, motion.rotation + 4, row.turn);
    row.centre[0] = middle.x;
    row.centre[1] = middle.y;
    row.centre[2] = middle.z;
    row.extent[0] = half.x;
    row.extent[1] = half.y;
    row.extent[2] = half.z;
    return row;
}
} // namespace

struct BodyProbe::Push { // Shaders/body_probe.comp
    float origin[4];
    std::int32_t size[4];
    float push;
};

BodyProbe::BodyProbe(SceneGpu& gpu)
    : gpu_(gpu), programs_(gpu,
                           {{{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER},
                             sizeof(Push)},
                            {std::vector<VkDescriptorType>(4, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER), sizeof(Push)},
                            {std::vector<VkDescriptorType>(3, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER), sizeof(Push)},
                            {std::vector<VkDescriptorType>(3, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER), sizeof(Push)}},
                           {{"body_probe.comp.air", Air}, {"body_probe.comp.liquid", Liquid}, {"body_probe.comp.grains", Grains}, {"body_probe.comp.springs", Springs}}) {}
BodyProbe::~BodyProbe() {
    gpu_.destroy(bodies_);
    gpu_.destroy(flows_);
    if (smooth_) vkDestroySampler(gpu_.device(), smooth_, nullptr);
}

bool BodyProbe::record(const ComputeRecording& to, const SimulationState& state, const SimulationMoment& moment, const RigidFrame& bodies, QString* error) {
    if (!smooth_) {
        VkSamplerCreateInfo sampler{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        sampler.magFilter = sampler.minFilter = VK_FILTER_LINEAR;
        sampler.addressModeU = sampler.addressModeV = sampler.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        if (!SceneGpu::check(vkCreateSampler(gpu_.device(), &sampler, nullptr, &smooth_), "vkCreateSampler", error)) {
            return false;
        }
    }
    const std::size_t count = bodies.motions.size();
    count_ = 0;
    if (count == 0) {
        return true;
    }
    const auto ensure = [&](GpuBuffer& buffer, std::size_t each) {
        if (buffer.size >= count * each) {
            return true;
        }
        gpu_.retire(buffer, to.frame);
        return gpu_.createBuffer((count + count / 2) * each, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, SceneGpu::HostMemory, &buffer, error);
    };
    if (!ensure(bodies_, sizeof(BodyRow)) || !ensure(flows_, sizeof(RigidFlow))) {
        return false;
    }
    auto* rows = static_cast<BodyRow*>(bodies_.mapped);
    for (std::size_t i = 0; i < count; ++i) {
        rows[i] = rowOf(*bodies.layout, i, bodies.motions[i]);
    }
    std::memset(flows_.mapped, 0, count * sizeof(RigidFlow));

    ComputePrograms::barrier(to.command);
    const auto measure = [&](Program program, const SimulationGrid& grid, float strength, const std::vector<ComputeBinding>& bindings) {
        Push push{{grid.origin.x, grid.origin.y, grid.origin.z, grid.voxel}, {grid.size[0], grid.size[1], grid.size[2], static_cast<std::int32_t>(count)}, strength};
        VkDescriptorSet set = VK_NULL_HANDLE;
        if (!programs_.prepare(program, error) || !programs_.bind(to, program, bindings, &set, error)) {
            return false;
        }
        programs_.dispatch(to.command, program, set, &push, static_cast<std::uint32_t>((count + Group - 1) / Group));
        ComputePrograms::barrier(to.command);
        return true;
    };
    const auto valuesOf = [&](std::int32_t row) -> const std::vector<float>& { return moment.rows[static_cast<std::size_t>(row)].values; };
    for (std::size_t v = 0; v < state.volumes.size() && v < moment.volumes.size(); ++v) {
        const VolumeState& volume = state.volumes[v];
        const float push = moment.volumes[v].bodies && moment.volumes[v].guide < 0 && volume.velocity ? valuesOf(moment.volumes[v].solver)[SolverValues::Push] : 0.0F;
        if (push > 0.0F && !measure(Air, volume.grid, push,
                                    {ComputeBinding::of(bodies_), ComputeBinding::of(flows_), ComputeBinding::sampled(smooth_, volume.table.view),
                                     ComputeBinding::sampled(smooth_, volume.velocity.view)})) {
            return false;
        }
    }
    if (moment.liquid.bodies && !state.liquid.isEmpty()) {
        const std::vector<float>& values = valuesOf(moment.liquid.solver);
        const float density = values[LiquidSolverValues::Density] * values[LiquidSolverValues::Push];
        if (density > 0.0F && !measure(Liquid, state.liquid.grid, density,
                                       {ComputeBinding::of(bodies_), ComputeBinding::of(flows_), ComputeBinding::of(state.liquid.level), ComputeBinding::of(state.liquid.flow)})) {
            return false;
        }
    }
    if (moment.grains.bodies && state.grains.pushes.buffer) {
        const float push = valuesOf(moment.grains.solver)[GranularSolverValues::Push];
        if (push > 0.0F && !measure(Grains, {}, push, {ComputeBinding::of(bodies_), ComputeBinding::of(flows_), ComputeBinding::of(state.grains.pushes)})) {
            return false;
        }
    }
    if (moment.deformer.bodies && state.deformer.pushes.buffer) {
        const float push = valuesOf(moment.deformer.solver)[DeformerSolverValues::Push]; // it is in what they felt
        if (push > 0.0F && !measure(Springs, {}, 1.0F, {ComputeBinding::of(bodies_), ComputeBinding::of(flows_), ComputeBinding::of(state.deformer.pushes)})) {
            return false;
        }
    }
    VkMemoryBarrier toHost{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    toHost.srcAccessMask = VK_ACCESS_SHADER_WRITE_BIT;
    toHost.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    vkCmdPipelineBarrier(to.command, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &toHost, 0, nullptr, 0, nullptr);
    count_ = count;
    return true;
}

std::vector<RigidFlow> BodyProbe::read() const {
    std::vector<RigidFlow> flows(count_);
    if (count_ > 0) {
        std::memcpy(static_cast<void*>(flows.data()), flows_.mapped, count_ * sizeof(RigidFlow));
    }
    return flows;
}
