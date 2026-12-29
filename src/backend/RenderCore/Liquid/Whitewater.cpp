#include "Whitewater.h"

#include "LiquidSolver.h"

#include "backend/RenderCore/Particles/ParticleSolver.h"
#include "backend/RenderCore/Simulation/SimulationTables.h"

#include <algorithm>
#include <array>

namespace {

constexpr std::size_t Bindings = SimulationTables::Count + 14; // those of the liquid, and three
constexpr std::uint32_t Group = 256;
constexpr VkDeviceSize Arguments = LiquidSolver::ParticleArguments * 4;

} // namespace

struct Whitewater::Push { // Shaders/Simulation/liquid.glsl
    float origin[4];
    std::int32_t size[4];
    std::int32_t inner[4];
    std::int32_t range[4]; // first word, places in an array, capacity, emitter
    float dt, time, begun, ended, frame, band;
    std::int32_t walls, number;
    float a[8]; // gravity, surface tension, density
};

Whitewater::Whitewater(SceneGpu& gpu)
    : gpu_(gpu), programs_(gpu, {{std::vector<VkDescriptorType>(Bindings, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER), sizeof(Push)}},
                           {{"liquid_whitewater.comp.count", 0}, {"liquid_whitewater.comp.sum", 0}, {"liquid_whitewater.comp.place", 0}, {"liquid_whitewater.comp.drive", 0}}) {
    static_assert(sizeof(Push) == 128, "Vulkan guarantees 128 bytes");
}
Whitewater::~Whitewater() { dropScratch(UINT64_MAX); }
void Whitewater::dropScratch(std::uint64_t frame) {
    if (used_ <= frame) {
        gpu_.retire(offsets_, used_);
    }
}

bool Whitewater::bind(const ComputeRecording& to, const SimulationStep& step, const std::vector<ComputeBinding>& tables, const LiquidState& liquid, VkBuffer words, VkBuffer born,
                      Bound* bound, QString* error) {
    for (std::size_t p = 0; p < Programs; ++p) {
        if (!programs_.prepare(p, error)) {
            return false;
        }
    }
    const VkDeviceSize bytes = ParticleSolver::offsetsBytes(liquid.room);
    if (offsets_.size < bytes) {
        gpu_.retire(offsets_, used_);
        if (!gpu_.createBuffer(bytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &offsets_, error)) {
            return false;
        }
    }
    used_ = to.frame;
    std::vector<ComputeBinding> bindings = tables;
    for (const GpuBuffer* buffer : {&liquid.particles, &liquid.head, &liquid.flow, &liquid.level}) {
        bindings.push_back(ComputeBinding::of(*buffer));
    }
    bindings.resize(Bindings - 3, ComputeBinding::of(liquid.head)); // what only the liquid itself needs
    bindings.push_back(ComputeBinding::of(words));
    bindings.push_back(ComputeBinding::of(offsets_));
    bindings.push_back(ComputeBinding::of(born));
    *bound = {VK_NULL_HANDLE, &step, &liquid};
    return programs_.bind(to, 0, bindings, &bound->set, error);
}

Whitewater::Push Whitewater::pushOf(const Bound& bound, const Moment& now, const Window& window) const {
    using namespace LiquidSolverValues;
    const std::vector<float>& v = bound.step->liquid.solver;
    const SimulationGrid& grid = bound.liquid->grid;
    const std::int32_t capacity = bound.step->systems[static_cast<std::size_t>(bound.step->liquid.whitewater)].capacity;
    Push push{};
    const float origin[4] = {grid.origin.x, grid.origin.y, grid.origin.z, grid.voxel};
    std::copy(std::begin(origin), std::end(origin), push.origin);
    std::copy(grid.size, grid.size + 3, push.size);
    push.size[3] = bound.liquid->room;
    const std::array<std::int32_t, 3> inner = liquidCellsOf(v, grid.voxel);
    std::copy(inner.begin(), inner.end(), push.inner);
    push.range[0] = static_cast<std::int32_t>(window.base);
    push.range[1] = static_cast<std::int32_t>(ParticleChunk::spanOf(capacity));
    push.range[2] = capacity;
    push.range[3] = bound.step->liquid.whitewater;
    push.dt = now.dt;
    push.walls = LiquidSolver::wallsOf(v[Walls]);
    push.number = now.serial;
    std::copy_n(v.begin() + Gravity, 3, push.a);
    push.a[3] = v[Tension];
    push.a[4] = v[Density];
    push.a[5] = static_cast<float>(window.chunk);
    return push;
}

void Whitewater::count(VkCommandBuffer command, const Bound& bound, const Moment& now) {
    const Push push = pushOf(bound, now, {});
    programs_.dispatchIndirect(command, Count, bound.set, &push, bound.liquid->head.buffer, Arguments);
    ComputePrograms::barrier(command);
    programs_.dispatch(command, Sum, bound.set, &push, 1);
}
void Whitewater::place(VkCommandBuffer command, const Bound& bound, const Moment& now, const Window& window) {
    const Push push = pushOf(bound, now, window);
    programs_.dispatchIndirect(command, Place, bound.set, &push, bound.liquid->head.buffer, Arguments);
}
void Whitewater::drive(VkCommandBuffer command, const Bound& bound, const Moment& now, const Window& window) {
    const Push push = pushOf(bound, now, window);
    const std::int32_t places = window.chunk < 0 ? push.range[2] : std::min(push.range[2] - (window.chunk << ParticleChunk::Shift), ParticleChunk::Particles);
    const std::uint32_t groups = (static_cast<std::uint32_t>(std::max(places, 0)) + Group - 1) / Group;
    const std::uint32_t across = std::clamp(groups, 1U, 32768U);
    programs_.dispatch(command, Drive, bound.set, &push, across, (groups + across - 1) / across);
}
