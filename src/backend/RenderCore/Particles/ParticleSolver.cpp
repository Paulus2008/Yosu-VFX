#include "ParticleSolver.h"

#include "backend/RenderCore/Simulation/SimulationTables.h"

#include <QObject>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>

namespace {

constexpr std::uint32_t Group = ParticleChunk::Group;
constexpr std::uint32_t MostGroups = 65535; // of a dispatch along an axis: any GPU has them
constexpr VkDeviceSize GatheredBytes = VkDeviceSize(16) * VolumeState::Brick * VolumeState::Brick * VolumeState::Brick; // of a brick
constexpr VkDeviceSize CrowdCellBytes = 32;
constexpr float LeastRadius = 0.9F; // cells a particle reaches
constexpr float MostRadius = 12.0F;

enum Layout : std::size_t { ParticleLayout, TransferLayout };

std::vector<ComputePrograms::Layout> layoutsOf(std::uint32_t particles, std::uint32_t transfer) {
    constexpr VkDescriptorType Buffer = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    constexpr VkDescriptorType Sampled = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    constexpr VkDescriptorType Image = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    std::vector<VkDescriptorType> first(SimulationTables::Count, Buffer);
    first.insert(first.end(), {Buffer, Buffer, Sampled, Sampled, Buffer, Buffer, Buffer, Buffer});
    first.insert(first.end(), 3 * MostSimulationVolumes, Sampled);
    return {{first, particles}, {{Buffer, Buffer, Buffer, Image, Image, Sampled, Buffer, Buffer}, transfer}};
}

} // namespace

struct ParticleSolver::Push { // Shaders/particles.comp
    std::uint32_t base, span, first;
    std::int32_t count, capacity;
    std::uint32_t born;
    std::int32_t births;
    std::uint32_t low, high, traced;
    std::int32_t emitter, firstForce, forces, firstCollider, colliders;
    float dt, time, before, after, frame;
    std::uint32_t parentBase, parentSpan;
    std::int32_t crowdCells, traces;
};
struct ParticleSolver::TransferPush { // Shaders/particle_inject.comp
    float origin[4];
    std::int32_t size[4];
    float amounts[4];
    float radius, dt;
    std::int32_t count;
    std::uint32_t base, span, traced;
};

ParticleSolver::ParticleSolver(SceneGpu& gpu)
    : gpu_(gpu), programs_(gpu, layoutsOf(sizeof(Push), sizeof(TransferPush)),
                           {{"particles.comp.move", ParticleLayout}, {"particles.comp.emit", ParticleLayout}, {"particles.comp.count", ParticleLayout},
                            {"particles.comp.sum", ParticleLayout}, {"particles.comp.place", ParticleLayout}, {"particles.comp.gather", ParticleLayout},
                            {"particle_inject.comp.mark", TransferLayout}, {"particle_inject.comp.splat", TransferLayout}, {"particle_inject.comp.inject", TransferLayout}}) {
    static_assert(sizeof(Push) <= 128 && sizeof(TransferPush) <= 128, "Vulkan guarantees 128 bytes");
}
ParticleSolver::~ParticleSolver() {
    dropScratch(UINT64_MAX);
    gpu_.destroy(none_);
    if (smooth_) vkDestroySampler(gpu_.device(), smooth_, nullptr);
}
void ParticleSolver::dropScratch(std::uint64_t frame) {
    if (used_ <= frame) {
        gpu_.retire(crowds_, used_);
        for (GpuBuffer& room : gathered_) {
            gpu_.retire(room, used_);
        }
        gathered_.clear();
    }
}

ParticleSolver::Moment ParticleSolver::next(const SimulationStep& step, double seconds, double frame, int part, int parts, std::vector<ParticleSystem>* systems) {
    const double dt = frame / parts;
    Moment now;
    now.dt = static_cast<float>(dt);
    now.time = static_cast<float>(seconds + part * dt);
    now.before = static_cast<float>(part) / static_cast<float>(parts);
    now.after = static_cast<float>(part + 1) / static_cast<float>(parts);
    now.frame = static_cast<float>(frame);
    for (std::size_t i = 0; i < systems->size(); ++i) {
        ParticleSystem& system = (*systems)[i];
        system.owed += static_cast<double>(step.systems[i].rate) * dt;
        const double whole = std::floor(system.owed + 1e-9);
        system.owed -= whole;
        // More than there is room for: only the last ones stay.
        const auto born = static_cast<std::uint32_t>(std::min(whole, 4.0e9));
        const std::uint32_t kept = std::min(born, static_cast<std::uint32_t>(system.capacity));
        now.births.push_back({system.born + (born - kept), static_cast<std::int32_t>(kept)});
        system.born += born;
    }
    return now;
}

std::vector<int> ParticleSolver::levelsOf(const SimulationStep& step) {
    std::vector<int> levels(step.systems.size(), 0);
    for (std::size_t i = 0; i < levels.size(); ++i) {
        const std::int32_t parent = step.systems[i].parent;
        levels[i] = parent >= 0 ? levels[static_cast<std::size_t>(parent)] + 1 : 0;
    }
    return levels;
}
VkDeviceSize ParticleSolver::offsetsBytes(std::int32_t parents) {
    const auto count = static_cast<VkDeviceSize>(parents);
    return (2 + (count + Group - 1) / Group + count) * sizeof(std::uint32_t);
}

bool ParticleSolver::bind(const ComputeRecording& to, const SimulationStep& step, const std::vector<ComputeBinding>& tables, const Pictures& pictures, const Memory& memory,
                          Bound* out, QString* error) {
    if (!smooth_) {
        VkSamplerCreateInfo sampler{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
        sampler.magFilter = sampler.minFilter = VK_FILTER_LINEAR;
        sampler.addressModeU = sampler.addressModeV = sampler.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
        if (!SceneGpu::check(vkCreateSampler(gpu_.device(), &sampler, nullptr, &smooth_), "vkCreateSampler", error)) {
            return false;
        }
    }
    if (!none_) {
        GpuImageShape cell;
        cell.format = VolumeBricks::FieldFormat;
        cell.usage = VK_IMAGE_USAGE_STORAGE_BIT | VK_IMAGE_USAGE_SAMPLED_BIT;
        cell.width = cell.height = cell.depth = 1;
        if (!gpu_.createImage(cell, &none_, error)) {
            return false;
        }
    }
    // Never read: only its layout matters.
    VkImageMemoryBarrier ready{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    ready.dstAccessMask = VK_ACCESS_SHADER_READ_BIT;
    ready.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    ready.srcQueueFamilyIndex = ready.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    ready.image = none_.image;
    ready.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    vkCmdPipelineBarrier(to.command, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT, 0, 0, nullptr, 0, nullptr, 1, &ready);

    const bool spawns = std::any_of(step.systems.begin(), step.systems.end(), [](const SimulationStep::System& s) { return s.parent >= 0; });
    for (std::size_t program = Move; program <= Gather; ++program) {
        const bool needed = program <= Emit || (program == Gather ? hasCrowds(step) : spawns);
        if (needed && !programs_.prepare(program, error)) {
            return false;
        }
    }
    used_ = to.frame;
    crowdCells_ = 0;
    if (hasCrowds(step)) {
        std::int32_t most = 0;
        for (const SimulationStep::System& system : step.systems) {
            most = std::max(most, system.crowded ? system.capacity : 0);
        }
        crowdCells_ = 1 << 12;
        while (crowdCells_ < most && crowdCells_ < 1 << 22) {
            crowdCells_ *= 2;
        }
        const VkDeviceSize bytes = static_cast<VkDeviceSize>(crowdCells_) * CrowdCellBytes * static_cast<VkDeviceSize>(step.crowds);
        if (crowds_.size < bytes) {
            gpu_.retire(crowds_, used_);
            if (!gpu_.createBuffer(bytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &crowds_, error)) {
                return false;
            }
        }
    }
    const auto picture = [&](std::int32_t row) {
        const auto r = static_cast<std::size_t>(row);
        return row >= 0 && r < pictures.size() && pictures[r].view ? ComputeBinding::sampled(pictures[r].sampler, pictures[r].view, pictures[r].layout)
                                                                   : ComputeBinding::sampled(smooth_, to.blank, VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL);
    };
    out->step = &step;
    struct FlowGrid { // Shaders/particles.comp
        float origin[4];
        std::int32_t cells[4];
    };
    GpuBuffer flows;
    if (!gpu_.createBuffer(sizeof(FlowGrid) * MostSimulationVolumes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, SceneGpu::HostMemory, &flows, error)) {
        return false;
    }
    const ComputeBinding grids = ComputeBinding::of(flows);
    auto* domains = static_cast<unsigned char*>(flows.mapped);
    gpu_.retire(flows, to.frame);
    std::vector<ComputeBinding> fields;
    for (std::size_t i = 0; i < static_cast<std::size_t>(MostSimulationVolumes); ++i) {
        const VolumeState* volume = memory.volumes && i < memory.volumes->size() && (*memory.volumes)[i].velocity ? &(*memory.volumes)[i] : nullptr;
        FlowGrid grid{};
        if (volume) {
            grid = {{volume->grid.origin.x, volume->grid.origin.y, volume->grid.origin.z, volume->grid.voxel}, {volume->grid.size[0], volume->grid.size[1], volume->grid.size[2], 0}};
        }
        std::memcpy(domains + i * sizeof grid, &grid, sizeof grid);
        fields.push_back(ComputeBinding::sampled(smooth_, volume ? volume->table.view : none_.view));
        fields.push_back(ComputeBinding::sampled(smooth_, volume ? volume->velocity.view : none_.view));
        fields.push_back(ComputeBinding::sampled(smooth_, volume ? volume->scalars.view : none_.view));
    }
    out->sets.assign(step.systems.size(), VK_NULL_HANDLE);
    const ComputeBinding born = ComputeBinding::of(memory.born); // where there is nothing else
    for (std::size_t i = 0; i < step.systems.size(); ++i) {
        std::vector<ComputeBinding> bindings = tables;
        bindings.push_back(ComputeBinding::of(memory.words));
        bindings.push_back(crowds_.buffer ? ComputeBinding::of(crowds_) : born);
        bindings.push_back(picture(step.systems[i].mask));
        bindings.push_back(picture(step.systems[i].depth));
        bindings.push_back(memory.ways ? ComputeBinding::of(memory.ways) : born);
        bindings.push_back(born);
        bindings.push_back(step.systems[i].parent >= 0 ? memory.offsets[i] : born);
        bindings.push_back(grids);
        bindings.insert(bindings.end(), fields.begin(), fields.end());
        if (!programs_.bind(to, ParticleLayout, bindings, &out->sets[i], error)) {
            return false;
        }
    }
    return true;
}

ParticleSolver::Push ParticleSolver::pushOf(const Bound& bound, const Moment& now, std::size_t i, const Window& window) const {
    const SimulationStep::System& system = bound.step->systems[i];
    Push push{};
    push.base = window.base;
    push.span = static_cast<std::uint32_t>(ParticleChunk::spanOf(system.capacity));
    push.capacity = system.capacity;
    push.born = now.births[i].born;
    push.births = now.births[i].count;
    push.low = window.low;
    push.high = window.high;
    push.traced = window.traced;
    push.emitter = static_cast<std::int32_t>(i);
    push.firstForce = system.firstForce;
    push.forces = system.forces;
    push.firstCollider = system.firstCollider;
    push.colliders = system.colliders;
    push.dt = now.dt;
    push.time = now.time;
    push.before = now.before;
    push.after = now.after;
    push.frame = now.frame;
    push.crowdCells = crowdCells_;
    push.traces = system.traced ? 1 : 0;
    return push;
}

void ParticleSolver::run(VkCommandBuffer command, Program program, const Bound& bound, std::size_t system, const Push& push, std::uint32_t over) {
    const std::uint32_t groups = (over + Group - 1) / Group;
    if (groups > 0) {
        const std::uint32_t across = std::min(groups, MostGroups);
        programs_.dispatch(command, program, bound.sets[system], &push, across, (groups + across - 1) / across);
    }
}

void ParticleSolver::clearCrowds(VkCommandBuffer command, const Bound& bound) const {
    vkCmdFillBuffer(command, crowds_.buffer, 0, static_cast<VkDeviceSize>(crowdCells_) * CrowdCellBytes * static_cast<VkDeviceSize>(bound.step->crowds), 0);
}
void ParticleSolver::gather(VkCommandBuffer command, const Bound& bound, const Moment& now, std::size_t system, const Window& window, std::uint32_t first,
                            std::uint32_t count) {
    Push push = pushOf(bound, now, system, window);
    push.first = first;
    push.count = static_cast<std::int32_t>(count);
    for (std::int32_t i = 0; i < push.forces; ++i) {
        if (bound.step->forces[static_cast<std::size_t>(push.firstForce + i)].kind[0] == ForceRecord::Crowd) {
            push.emitter = push.firstForce + i;
            run(command, Gather, bound, system, push, count);
        }
    }
}
void ParticleSolver::emitNew(VkCommandBuffer command, const Bound& bound, const Moment& now, std::size_t system, const Window& window) {
    Push push = pushOf(bound, now, system, window);
    // The n-th goes to place n modulo the capacity: one or two stretches of them are here.
    const auto capacity = static_cast<std::uint64_t>(push.capacity);
    const std::uint64_t from = push.born;
    const std::uint64_t to = from + static_cast<std::uint64_t>(push.births);
    for (std::uint64_t round = from / capacity * capacity; round < to; round += capacity) {
        const std::uint64_t a = std::max(from, round + window.low);
        const std::uint64_t b = std::min(to, round + window.high);
        if (a < b) {
            push.first = static_cast<std::uint32_t>(a - from);
            push.count = static_cast<std::int32_t>(b - a);
            run(command, Emit, bound, system, push, static_cast<std::uint32_t>(b - a));
        }
    }
}
void ParticleSolver::move(VkCommandBuffer command, const Bound& bound, const Moment& now, std::size_t system, const Window& window, std::uint32_t first, std::uint32_t count) {
    Push push = pushOf(bound, now, system, window);
    push.first = first;
    push.count = static_cast<std::int32_t>(count);
    run(command, Move, bound, system, push, count);
}
void ParticleSolver::count(VkCommandBuffer command, const Bound& bound, const Moment& now, std::size_t system, const Window& parents, std::uint32_t first, std::uint32_t count) {
    Push push = pushOf(bound, now, system, {});
    push.first = first;
    push.count = static_cast<std::int32_t>(count);
    push.traced = parents.traced;
    push.parentBase = parents.base;
    push.parentSpan = static_cast<std::uint32_t>(ParticleChunk::spanOf(bound.step->systems[static_cast<std::size_t>(bound.step->systems[system].parent)].capacity));
    run(command, Count, bound, system, push, count);
}
void ParticleSolver::sum(VkCommandBuffer command, const Bound& bound, const Moment& now, std::size_t system, std::uint32_t count) {
    Push push = pushOf(bound, now, system, {});
    push.count = static_cast<std::int32_t>(count);
    run(command, Sum, bound, system, push, 1);
}
void ParticleSolver::place(VkCommandBuffer command, const Bound& bound, const Moment& now, std::size_t system, const Window& children, const Window& parents, std::uint32_t first,
                           std::uint32_t count) {
    Push push = pushOf(bound, now, system, children);
    push.first = first;
    push.count = static_cast<std::int32_t>(count);
    push.traced = parents.traced;
    push.parentBase = parents.base;
    push.parentSpan = static_cast<std::uint32_t>(ParticleChunk::spanOf(bound.step->systems[static_cast<std::size_t>(bound.step->systems[system].parent)].capacity));
    run(command, Place, bound, system, push, count);
}

// --- into a volume --------------------------------------------------------------

bool ParticleSolver::bindInjection(const ComputeRecording& to, VkBuffer words, VkBuffer ways, VkBuffer marks, Injecting* injecting, QString* error) {
    if (!programs_.prepare(Mark, error) || !programs_.prepare(Splat, error) || !programs_.prepare(Pour, error)) {
        return false;
    }
    const VolumeState& volume = *injecting->volume;
    const VkDeviceSize bytes = static_cast<VkDeviceSize>(volume.room) * GatheredBytes;
    if (bytes > gpu_.context().limits().maxStorageBufferRange) {
        *error = QObject::tr("The volume is too large for this GPU.");
        return false;
    }
    used_ = to.frame;
    gathered_.resize(std::max(gathered_.size(), injecting->room + 1));
    GpuBuffer& gathered = gathered_[injecting->room];
    if (gathered.size < bytes) {
        gpu_.retire(gathered, used_);
        if (!gpu_.createBuffer(bytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &gathered, error)) {
            return false;
        }
    }
    return programs_.bind(to, TransferLayout,
                          {ComputeBinding::of(words), ComputeBinding::of(ways), ComputeBinding::of(gathered), ComputeBinding::stored(volume.scalars.view),
                           ComputeBinding::stored(volume.velocity.view), ComputeBinding::sampled(smooth_, volume.table.view), ComputeBinding::of(volume.bricks),
                           ComputeBinding::of(marks)},
                          &injecting->set, error);
}
ParticleSolver::TransferPush ParticleSolver::transferOf(const Injecting& injecting, float dt) {
    const SimulationGrid& grid = injecting.volume->grid;
    TransferPush push{};
    push.origin[0] = grid.origin.x;
    push.origin[1] = grid.origin.y;
    push.origin[2] = grid.origin.z;
    push.origin[3] = grid.voxel;
    std::copy(grid.size, grid.size + 3, push.size);
    std::copy(injecting.injection->amounts, injecting.injection->amounts + 4, push.amounts);
    push.radius = std::clamp(injecting.injection->radius / grid.voxel, LeastRadius, MostRadius);
    push.dt = dt;
    return push;
}
void ParticleSolver::clearGathered(VkCommandBuffer command, const Injecting& injecting) const {
    vkCmdFillBuffer(command, gathered_[injecting.room].buffer, 0, static_cast<VkDeviceSize>(injecting.volume->room) * GatheredBytes, 0);
}
void ParticleSolver::transfer(VkCommandBuffer command, Program program, const Injecting& injecting, float dt, const Window& window, std::int32_t capacity, std::uint32_t first,
                              std::uint32_t count) {
    TransferPush push = transferOf(injecting, dt);
    push.size[3] = static_cast<std::int32_t>(first);
    push.count = static_cast<std::int32_t>(count);
    push.base = window.base;
    push.span = static_cast<std::uint32_t>(ParticleChunk::spanOf(capacity));
    push.traced = window.traced;
    const std::uint32_t groups = (count + 63) / 64;
    const std::uint32_t across = std::clamp(groups, 1U, 32768U);
    programs_.dispatch(command, program, injecting.set, &push, across, (groups + across - 1) / across);
}
void ParticleSolver::mark(VkCommandBuffer command, const Injecting& injecting, float dt, const Window& window, std::int32_t capacity, std::uint32_t first, std::uint32_t count) {
    transfer(command, Mark, injecting, dt, window, capacity, first, count);
}
void ParticleSolver::splat(VkCommandBuffer command, const Injecting& injecting, float dt, const Window& window, std::int32_t capacity, std::uint32_t first, std::uint32_t count) {
    transfer(command, Splat, injecting, dt, window, capacity, first, count);
}
void ParticleSolver::pour(VkCommandBuffer command, const Injecting& injecting, float dt) {
    const TransferPush push = transferOf(injecting, dt);
    programs_.dispatchIndirect(command, Pour, injecting.set, &push, injecting.volume->bricks.buffer, offsetof(VolumeBricks::Head, all));
}
