#include "GranularSolver.h"

#include "backend/RenderCore/Liquid/LiquidSolver.h"
#include "backend/RenderCore/Simulation/SimulationTables.h"

#include <QObject>

#include <algorithm>
#include <array>
#include <cmath>
#include <tuple>

namespace {

using namespace GranularSolverValues;

constexpr VkBufferUsageFlags Storage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
constexpr std::size_t Bindings = SimulationTables::Count + 7;

// Of Shaders/Simulation/grains.glsl.
constexpr VkDeviceSize HeadWords = 16;
constexpr VkDeviceSize ReportWords = 2;
constexpr int GrainArguments = 4;
constexpr int BlockArguments = 8;
constexpr VkDeviceSize BlockNodes = 512;
constexpr float Hardest = 5.0F;

constexpr int Kept = 5;        // parts the blocks stay right for: a grain goes 0.4 cells in each at most
constexpr int MostParts = 400; // of a frame
constexpr double Waves = 0.25; // cells a wave through the material goes in a part
constexpr double Falls = 0.3;  // and the fastest grain

float at(const std::vector<float>& values, int index) { return values[static_cast<std::size_t>(index)]; }
std::int64_t blocksOf(const SimulationGrid& grid) { return static_cast<std::int64_t>(grid.size[0] / 8) * (grid.size[1] / 8) * (grid.size[2] / 8); }
const EmitterRecord& madeOf(const SimulationStep& step) { return step.emitters[static_cast<std::size_t>(step.grains.system)]; }
double waveOf(const EmitterRecord& grains) { // m / s
    return std::sqrt((static_cast<double>(grains.shape[1]) + 2.0 * static_cast<double>(grains.shape[0])) * (grains.direction[3] > 0.5F ? static_cast<double>(Hardest) : 1.0));
}

} // namespace

std::uint32_t GrainState::lost(std::uint64_t finished) const {
    std::uint32_t most = 0;
    for (std::size_t i = 0; reports.mapped && i < Reports; ++i) {
        if (sent[i].frame > 0 && sent[i].frame <= finished) {
            most = std::max(most, static_cast<const std::uint32_t*>(reports.mapped)[i * ReportWords + 1]);
        }
    }
    return most;
}

struct GranularSolver::Push {
    float origin[4];
    std::int32_t size[4];
    std::int32_t range[4];
    float dt, time, begun, ended, frame;
    std::int32_t walls, number, emitter;
    float a[8];
    std::uint32_t base, span, places, unused;
    Push with(int which, std::initializer_list<float> values = {}) const {
        Push push = *this;
        push.number = which;
        std::copy(values.begin(), values.end(), push.a);
        return push;
    }
};

GranularSolver::GranularSolver(SceneGpu& gpu)
    : gpu_(gpu), programs_(gpu, {{std::vector<VkDescriptorType>(Bindings, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER), sizeof(Push)}},
                           {{"grains.comp.arguments", 0}, {"grains.comp.mark", 0}, {"grains.comp.list", 0}, {"grains.comp.solid", 0}, {"grains.comp.clear", 0}, {"grains.comp.mask", 0},
                            {"grains.comp.emit", 0}, {"grains.comp.scatter", 0}, {"grains.comp.grid", 0}, {"grains.comp.gather", 0}, {"grains.comp.settle", 0}, {"grains.comp.publish", 0}}) {
    static_assert(sizeof(Push) == 128, "Vulkan guarantees 128 bytes");
}
GranularSolver::~GranularSolver() { dropScratch(UINT64_MAX); }

// Passes with one set of buffers, each seeing what those before it wrote.
class GranularSolver::Recorder {
public:
    Recorder(ComputePrograms& programs, VkCommandBuffer command, VkDescriptorSet set, const GrainState& state, const Scratch& scratch)
        : programs_(programs), command_(command), set_(set), head_(state.head.buffer), blocks_(scratch.blocks.buffer),
          table_(static_cast<std::uint32_t>(blocksOf(state.grid))) {}
    void over(Program program, const Push& push, std::uint32_t x, std::uint32_t y = 1, std::uint32_t z = 1) {
        programs_.dispatch(command_, program, set_, &push, x, y, z);
        ComputePrograms::barrier(command_);
    }
    void grains(Program program, const Push& push) { indirect(program, push, GrainArguments); }
    void blocks(Program program, const Push& push) { indirect(program, push, BlockArguments); }
    void forgetBlocks() {
        vkCmdFillBuffer(command_, blocks_, 0, static_cast<VkDeviceSize>(table_) * 4, 0);
        ComputePrograms::barrier(command_);
    }
    std::uint32_t table() const { return table_; }

private:
    void indirect(Program program, const Push& push, int arguments) {
        programs_.dispatchIndirect(command_, program, set_, &push, head_, static_cast<VkDeviceSize>(arguments) * 4);
        ComputePrograms::barrier(command_);
    }
    ComputePrograms& programs_;
    VkCommandBuffer command_;
    VkDescriptorSet set_;
    VkBuffer head_;
    VkBuffer blocks_;
    std::uint32_t table_; // blocks of the domain
};

// --- room ------------------------------------------------------------------------------

bool GranularSolver::allocate(const SimulationGrid& grid, std::int32_t room, std::int32_t bodies, GrainState* out, QString* error) {
    *out = {};
    out->grid = grid;
    out->room = std::max(room, 256);
    out->bodies = bodies;
    const VkDeviceSize grains = static_cast<VkDeviceSize>(out->room) * GrainState::Words * 4;
    if (grains > gpu_.context().limits().maxStorageBufferRange || grains > gpu_.roomForFields()) {
        *error = QObject::tr("Sand and snow need %1 MB, more than the GPU has free: a larger Grain Separation helps.").arg(grains >> 20);
        *out = {};
        return false;
    }
    const auto make = [&](GpuBuffer* buffer, VkDeviceSize bytes, VkMemoryPropertyFlags memory = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) {
        return gpu_.createBuffer(bytes, Storage | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT, memory, buffer, error);
    };
    const bool ok = make(&out->grains, grains, SceneGpu::Roomy) && make(&out->head, HeadWords * 4) && make(&out->pushes, static_cast<VkDeviceSize>(std::max(bodies, 1)) * GrainState::PushWords * 4) &&
                    gpu_.createBuffer(ReportWords * 4 * GrainState::Reports, VK_BUFFER_USAGE_TRANSFER_DST_BIT, SceneGpu::HostMemory, &out->reports, error);
    if (!ok) {
        for (GpuBuffer* buffer : {&out->grains, &out->head, &out->pushes, &out->reports}) {
            gpu_.destroy(*buffer);
        }
        *out = {};
    }
    return ok;
}

void GranularSolver::report(const ComputeRecording& to, std::int32_t step, GrainState* state) {
    const std::size_t slot = static_cast<std::size_t>(step) % GrainState::Reports;
    const VkBufferCopy report{0, slot * ReportWords * 4, ReportWords * 4};
    vkCmdCopyBuffer(to.command, state->head.buffer, state->reports.buffer, 1, &report);
    VkMemoryBarrier toHost{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    toHost.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    toHost.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    vkCmdPipelineBarrier(to.command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &toHost, 0, nullptr, 0, nullptr);
    state->sent[slot] = {to.frame, step};
}
void GranularSolver::retire(GrainState& state, std::uint64_t frame) {
    for (GpuBuffer* buffer : {&state.grains, &state.head, &state.pushes, &state.reports}) {
        gpu_.retire(*buffer, frame);
    }
    state = {};
}
void GranularSolver::dropScratch(std::uint64_t frame) {
    if (scratch_.frame <= frame) {
        for (GpuBuffer* buffer : {&scratch_.blocks, &scratch_.nodes, &scratch_.solid}) {
            gpu_.retire(*buffer, scratch_.frame);
        }
        scratch_ = {};
    }
}

bool GranularSolver::prepare(const ComputeRecording& to, const SimulationStep& step, const std::vector<ComputeBinding>& tables, const Seen& seen, GrainState* state,
                             VkDescriptorSet* set, QString* error) {
    for (std::size_t p = 0; p < Programs; ++p) {
        if (!programs_.prepare(p, error)) {
            return false;
        }
    }
    const auto ensure = [&](GpuBuffer& buffer, VkDeviceSize bytes) {
        if (buffer.size >= bytes) {
            return true;
        }
        gpu_.retire(buffer, scratch_.frame);
        return gpu_.createBuffer(bytes, Storage, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &buffer, error);
    };
    // Full blocks hold 4096 grains; round a heap most are not, and some have none.
    const auto wanted = static_cast<std::int64_t>((static_cast<double>(state->room) / 256.0 + 1024.0) * static_cast<double>(state->spare));
    const auto places = static_cast<std::int32_t>(std::min(wanted, blocksOf(state->grid)));
    const VkDeviceSize nodes = static_cast<VkDeviceSize>(places) * BlockNodes * 16;
    if (!ensure(scratch_.blocks, static_cast<VkDeviceSize>(blocksOf(state->grid) + places) * 4) || !ensure(scratch_.nodes, nodes) ||
        !ensure(scratch_.solid, step.grains.colliders > 0 ? nodes * 2 : 32)) {
        return false;
    }
    scratch_.places = places;
    scratch_.frame = to.frame;
    if (step.grains.bodies > state->bodies) { // some broke
        gpu_.retire(state->pushes, to.frame);
        state->bodies = step.grains.bodies * 2;
        if (!gpu_.createBuffer(static_cast<VkDeviceSize>(state->bodies) * GrainState::PushWords * 4, Storage, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &state->pushes, error)) {
            return false;
        }
        vkCmdFillBuffer(to.command, state->pushes.buffer, 0, VK_WHOLE_SIZE, 0);
    }
    std::vector<ComputeBinding> bindings = tables;
    for (const GpuBuffer* buffer : std::initializer_list<const GpuBuffer*>{&state->grains, &state->head, &scratch_.blocks, &scratch_.nodes, &scratch_.solid}) {
        bindings.push_back(ComputeBinding::of(*buffer));
    }
    bindings.push_back(ComputeBinding::of(seen.words));
    bindings.push_back(ComputeBinding::of(state->pushes));
    ComputePrograms::barrier(to.command);
    return programs_.bind(to, 0, bindings, set, error);
}

GranularSolver::Push GranularSolver::pushOf(const SimulationStep& step, const Seen& seen, const GrainState& state, double frameSeconds) const {
    const SimulationStep::Grains& grains = step.grains;
    const SimulationGrid& grid = state.grid;
    Push push{};
    const float origin[4] = {grid.origin.x, grid.origin.y, grid.origin.z, grid.voxel};
    std::copy(std::begin(origin), std::end(origin), push.origin);
    std::copy(grid.size, grid.size + 3, push.size);
    push.size[3] = std::min(state.room, seen.capacity);
    const std::int32_t range[4] = {grains.firstForce, grains.forces, grains.firstCollider, grains.colliders};
    std::copy(std::begin(range), std::end(range), push.range);
    push.ended = 1.0F;
    push.frame = static_cast<float>(frameSeconds);
    push.walls = LiquidSolver::wallsOf(at(grains.solver, Walls));
    push.emitter = grains.system;
    push.base = seen.base;
    push.span = static_cast<std::uint32_t>(ParticleChunk::spanOf(seen.capacity));
    push.places = static_cast<std::uint32_t>(scratch_.places);
    push.unused = static_cast<std::uint32_t>(grains.unused[0] | grains.unused[1] << 3 | grains.unused[2] << 6);
    return push;
}

// --- steps -----------------------------------------------------------------------------

GranularSolver::Pace GranularSolver::paceOf(const SimulationStep& step, double frameSeconds) {
    const std::vector<float>& v = step.grains.solver;
    const double h = static_cast<double>(step.grains.grid.voxel);
    const double wave = waveOf(madeOf(step));
    // What falls through all of the domain, or is poured.
    const auto lengthOf = [](const float* a) { return std::sqrt(static_cast<double>(a[0]) * a[0] + static_cast<double>(a[1]) * a[1] + static_cast<double>(a[2]) * a[2]); };
    const double deep = static_cast<double>(std::max({at(v, Size), at(v, Size + 1), at(v, Size + 2)}));
    double fastest = std::sqrt(2.0 * lengthOf(v.data() + Gravity) * deep);
    for (std::size_t i = 0; i < step.grains.once.size(); ++i) {
        fastest = std::max(fastest, lengthOf(step.emitters[static_cast<std::size_t>(step.grains.firstSource) + i].direction));
    }
    const double wanted = std::ceil(frameSeconds / h * std::max(wave / Waves, fastest / Falls));
    Pace pace;
    pace.parts = static_cast<int>(std::clamp(wanted, 1.0, static_cast<double>(MostParts)));
    const double bears = Waves * h * pace.parts / (frameSeconds * std::max(wave, 1e-9)); // of the wave it can follow
    pace.softer = static_cast<float>(std::min(bears * bears, 1.0));
    return pace;
}

void GranularSolver::spread(Recorder& run, const Push& base) {
    run.over(Arguments, base.with(1), 1);
    run.forgetBlocks();
    run.grains(Mark, base);
    const std::uint32_t groups = (run.table() + 255) / 256;
    const std::uint32_t across = std::min(groups, 32768U);
    run.over(List, base, across, (groups + across - 1) / across);
    run.over(Arguments, base.with(0), 1);
}

void GranularSolver::pour(Recorder& run, const SimulationStep& step, const Push& base, int seed, bool once) {
    const SimulationStep::Grains& grains = step.grains;
    bool cleared = false;
    for (std::size_t i = 0; i < grains.once.size(); ++i) {
        std::array<std::int32_t, 3> first{};
        std::array<std::int32_t, 3> last{};
        const std::size_t emitter = static_cast<std::size_t>(grains.firstSource) + i;
        if (grains.once[i] != once || !cellsRound(step, emitter, grains.grid, &first, &last)) {
            continue;
        }
        if (!cleared || once) { // sources that pour may overlap: they see each other a few parts later
            run.blocks(Clear, base);
            run.grains(Mask, base);
            cleared = true;
        }
        const auto groups = [&](std::size_t axis) { return static_cast<std::uint32_t>((last[axis] - first[axis] + 3) / 4); };
        run.over(Emit, base.with(seed + static_cast<int>(i), {static_cast<float>(emitter), static_cast<float>(first[0]), static_cast<float>(first[1]), static_cast<float>(first[2])}),
                 groups(0), groups(1), groups(2));
        if (once) {
            spread(run, base);
        } else {
            run.over(Arguments, base.with(0), 1);
        }
    }
}

bool GranularSolver::fill(const ComputeRecording& to, const SimulationStep& step, const std::vector<ComputeBinding>& tables, const Seen& seen, GrainState* state, QString* error) {
    vkCmdFillBuffer(to.command, state->head.buffer, 0, VK_WHOLE_SIZE, 0);
    vkCmdFillBuffer(to.command, state->pushes.buffer, 0, VK_WHOLE_SIZE, 0);
    VkDescriptorSet set = VK_NULL_HANDLE;
    if (!prepare(to, step, tables, seen, state, &set, error)) {
        return false;
    }
    Recorder run(programs_, to.command, set, *state, scratch_);
    const Push base = pushOf(step, seen, *state, 1.0);
    spread(run, base);
    pour(run, step, base, static_cast<int>(std::lround(at(step.grains.solver, Seed))) * 4096, true);
    run.grains(Publish, base);
    report(to, 0, state);
    return true;
}

bool GranularSolver::advance(const ComputeRecording& to, const SimulationStep& step, const std::vector<ComputeBinding>& tables, const Moment& now, const Seen& seen,
                             GrainState* state, QString* error) {
    VkDescriptorSet set = VK_NULL_HANDLE;
    if (!prepare(to, step, tables, seen, state, &set, error)) {
        return false;
    }
    Recorder run(programs_, to.command, set, *state, scratch_);
    const std::vector<float>& v = step.grains.solver;
    const Pace pace = paceOf(step, now.frameSeconds);
    const int parts = std::max((pace.parts + now.parts - 1) / now.parts, 1);
    const double share = 1.0 / now.parts;
    const double dt = now.frameSeconds * share / parts;
    Push base = pushOf(step, seen, *state, now.frameSeconds);
    base.dt = static_cast<float>(dt);
    const bool pours = std::any_of(step.grains.once.begin(), step.grains.once.end(), [](bool once) { return !once; });
    const float unit = state->grid.voxel / base.dt; // of a speed on the grid, m / s
    const float grain = std::pow(0.5F * state->grid.voxel, 3.0F) * std::max(at(v, Density), 1.0F);
    const int serial = now.step * now.parts + now.part;
    for (int from = 0; from < parts; from += Kept) {
        const int until = std::min(from + Kept, parts);
        base.begun = static_cast<float>(share * (now.part + static_cast<double>(from) / parts));
        base.ended = static_cast<float>(share * (now.part + static_cast<double>(until) / parts));
        spread(run, base);
        if (pours) {
            pour(run, step, base, static_cast<int>(std::lround(at(v, Seed))) * 4096 + (serial * MostParts + from) * 64 + 1, false);
            spread(run, base);
        }
        if (step.grains.colliders > 0) {
            run.blocks(Solid, base);
        }
        for (int part = from; part < until; ++part) {
            base.time = static_cast<float>(now.seconds + now.frameSeconds * share * now.part + part * dt);
            run.blocks(Clear, base);
            run.grains(Scatter, base.with(0, {pace.softer}));
            run.blocks(Grid, base.with(0, {at(v, Gravity), at(v, Gravity + 1), at(v, Gravity + 2)}));
            run.grains(Gather, base);
        }
        if (step.grains.bodies > 0) { // as forces, over the whole frame
            const Push settle = base.with(now.part == 0 && from == 0 ? 1 : 0, {grain * unit / static_cast<float>(now.frameSeconds), unit, static_cast<float>(step.grains.bodies)});
            run.over(Settle, settle, static_cast<std::uint32_t>((step.grains.bodies + 15) / 16));
        }
    }
    base.dt = static_cast<float>(now.frameSeconds * share);
    run.grains(Publish, base);
    if (now.part == now.parts - 1) {
        report(to, now.step + 1, state);
    }
    return true;
}
