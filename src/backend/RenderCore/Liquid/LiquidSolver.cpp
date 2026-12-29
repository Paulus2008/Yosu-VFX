#include "LiquidSolver.h"

#include "backend/RenderCore/Simulation/SimulationTables.h"

#include <QObject>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <tuple>
#include <utility>

namespace {

using namespace LiquidSolverValues;

constexpr VkBufferUsageFlags Storage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
constexpr std::size_t Bindings = SimulationTables::Count + 11;

// Of Shaders/Simulation/liquid.glsl.
constexpr VkDeviceSize HeadWords = 128;
constexpr VkDeviceSize ReportWords = std::tuple_size_v<decltype(LiquidFrame::counts)>;
constexpr int BlockArguments = 28;
constexpr int HoleArguments = 32;
constexpr int GridArguments = 36;
constexpr int Grids = 8;

// Rounds of the pressure at most, and what is left of r . z when it is done.
constexpr int FlowRounds = 32;
constexpr float FlowRest = 1e-8F;
constexpr int SpreadRounds = 12;
constexpr float SpreadRest = 1e-4F;
constexpr float CellsAPart = 3.0F;   // the fastest goes in a part of a frame
constexpr float Ripples = 26.0F;     // 4 pi / 0.7^2: the shortest ones on water move less than a cell a part
constexpr int MostParts = 16;
constexpr int Extensions = 8;        // cells the flow goes on outside

float at(const std::vector<float>& values, int index) { return values[static_cast<std::size_t>(index)]; }
// Particles along the edge of a cell.
int edgeOf(const std::vector<float>& solver) { return std::clamp(static_cast<int>(std::lround(at(solver, Scale))), 1, 3); }

std::int32_t blocksOf(const SimulationGrid& grid) { return grid.size[0] / 8 * (grid.size[1] / 8) * (grid.size[2] / 8); }
VkDeviceSize cellsOfGrids(const SimulationGrid& grid) {
    VkDeviceSize sum = 0;
    std::int32_t size[3] = {grid.size[0], grid.size[1], grid.size[2]};
    for (int g = 0; g < Grids; ++g) {
        sum += static_cast<VkDeviceSize>(size[0]) * static_cast<VkDeviceSize>(size[1]) * static_cast<VkDeviceSize>(size[2]);
        for (std::int32_t& s : size) {
            s = (s + 1) / 2;
        }
    }
    return sum;
}
struct ScratchSizes {
    explicit ScratchSizes(const SimulationGrid& grid)
        : before(grid.voxels() * 12), work(grid.voxels() * 32),
          solid((static_cast<VkDeviceSize>(grid.size[0]) + 1) * (static_cast<VkDeviceSize>(grid.size[1]) + 1) * (static_cast<VkDeviceSize>(grid.size[2]) + 1) * 4),
          coefficients(cellsOfGrids(grid) * 16), vectors(cellsOfGrids(grid) * 8 + grid.voxels() * 12), blocks((static_cast<VkDeviceSize>(blocksOf(grid)) * 20 + 128) * 4) {}
    VkDeviceSize before, work, solid, coefficients, vectors, blocks;
    VkDeviceSize sum() const { return before + work + solid + coefficients + vectors + blocks; }
};
VkDeviceSize stateBytes(const SimulationGrid& grid, std::int32_t room) {
    return grid.voxels() * 16 + static_cast<VkDeviceSize>(room) * LiquidParticles::Words * 4 + (HeadWords + ReportWords * LiquidState::Reports) * 4;
}

} // namespace

LiquidState::Report LiquidState::report(std::uint64_t finished) const {
    Report latest;
    for (std::size_t i = 0; reports.mapped && i < Reports; ++i) {
        if (sent[i].frame > 0 && sent[i].frame <= finished && (latest.frame == 0 || sent[i].step > latest.step)) {
            const auto* words = static_cast<const std::uint32_t*>(reports.mapped) + i * ReportWords;
            latest = {sent[i].frame, sent[i].step, words[0], words[1], words[14], words[5], words[6], words[7]};
        }
    }
    return latest;
}

struct LiquidSolver::Push {
    float origin[4];
    std::int32_t size[4];
    std::int32_t inner[4];
    std::int32_t range[4];
    float dt, time, begun, ended, frame, band;
    std::int32_t walls, number;
    float a[8];
    Push with(int which, std::initializer_list<float> values = {}) const {
        Push push = *this;
        push.number = which;
        std::copy(values.begin(), values.end(), push.a);
        return push;
    }
};

LiquidSolver::LiquidSolver(SceneGpu& gpu)
    : gpu_(gpu), programs_(gpu, {{std::vector<VkDescriptorType>(Bindings, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER), sizeof(Push)}},
                           {{"liquid_particles.comp.arguments", 0}, {"liquid_particles.comp.mask", 0}, {"liquid_particles.comp.drive", 0}, {"liquid_particles.comp.scatter", 0}, {"liquid_particles.comp.spread", 0},
                            {"liquid_particles.comp.gather", 0},                            {"liquid_particles.comp.holes", 0}, {"liquid_particles.comp.move", 0}, {"liquid_grid.comp.emit", 0}, {"liquid_grid.comp.weigh", 0}, {"liquid_grid.comp.seed", 0},
                            {"liquid_grid.comp.mark", 0}, {"liquid_grid.comp.active", 0}, {"liquid_grid.comp.list", 0}, {"liquid_grid.comp.clear", 0}, {"liquid_grid.comp.solid", 0},
                            {"liquid_grid.comp.carry", 0}, {"liquid_grid.comp.combine", 0}, {"liquid_grid.comp.deepen", 0}, {"liquid_grid.comp.curl", 0},
                            {"liquid_grid.comp.force", 0}, {"liquid_grid.comp.viscous", 0}, {"liquid_grid.comp.extend", 0}, {"liquid_grid.comp.sea", 0}, {"liquid_grid.comp.wall", 0},
                            {"liquid_grid.comp.back", 0}, {"liquid_pressure.comp.curve", 0}, {"liquid_pressure.comp.build", 0}, {"liquid_pressure.comp.coarsen", 0},
                            {"liquid_pressure.comp.start", 0}, {"liquid_pressure.comp.relax", 0}, {"liquid_pressure.comp.solve", 0}, {"liquid_pressure.comp.restrict", 0}, 
                            {"liquid_pressure.comp.apply", 0}, {"liquid_pressure.comp.sum", 0}, {"liquid_pressure.comp.scalar", 0}, {"liquid_pressure.comp.advance", 0},
                            {"liquid_pressure.comp.turn", 0}, {"liquid_pressure.comp.project", 0}}), sea_(gpu) {
    static_assert(sizeof(Push) == 128, "Vulkan guarantees 128 bytes");
}
LiquidSolver::~LiquidSolver() { dropScratch(UINT64_MAX); }

// Passes with one set of buffers, each seeing what those before it wrote.
class LiquidSolver::Recorder {
public:
    Recorder(ComputePrograms& programs, VkCommandBuffer command, VkDescriptorSet set, VkBuffer head) : programs_(programs), command_(command), set_(set), head_(head) {}
    void over(Program program, const Push& push, std::uint32_t x, std::uint32_t y = 1, std::uint32_t z = 1) {
        programs_.dispatch(command_, program, set_, &push, x, y, z);
        ComputePrograms::barrier(command_);
    }
    // As many workgroups as these words of the head say.
    void indirect(Program program, const Push& push, int arguments) {
        programs_.dispatchIndirect(command_, program, set_, &push, head_, static_cast<VkDeviceSize>(arguments) * 4);
        ComputePrograms::barrier(command_);
    }
    void blocks(Program program, const Push& push) { indirect(program, push, BlockArguments); }
    void particles(Program program, const Push& push) { indirect(program, push, ParticleArguments); }
    VkCommandBuffer command() const { return command_; }

private:
    ComputePrograms& programs_;
    VkCommandBuffer command_;
    VkDescriptorSet set_;
    VkBuffer head_;
};

// --- room ------------------------------------------------------------------------------

std::uint64_t LiquidSolver::bytesOf(const SimulationGrid& grid, std::int32_t room) { return stateBytes(grid, room) + ScratchSizes(grid).sum(); }

bool LiquidSolver::allocate(const SimulationGrid& grid, std::int32_t room, LiquidState* out, QString* error) {
    *out = {};
    out->grid = grid;
    out->room = std::max(room, 256);
    const ScratchSizes sizes(grid);
    const VkDeviceSize particles = static_cast<VkDeviceSize>(out->room) * LiquidParticles::Words * 4;
    const std::uint64_t have = scratch_.grid.isEmpty() ? 0 : ScratchSizes(scratch_.grid).sum();
    const std::uint64_t needed = bytesOf(grid, out->room);
    if (std::max({sizes.work, sizes.coefficients, sizes.vectors, particles}) > gpu_.context().limits().maxStorageBufferRange || needed > gpu_.roomForFields() + have) {
        *error = QObject::tr("The liquid needs %1 MB, more than the GPU has free: a larger Particle Separation or a smaller Size helps.").arg(needed >> 20);
        *out = {};
        return false;
    }
    const auto make = [&](GpuBuffer* buffer, VkDeviceSize bytes, VkMemoryPropertyFlags memory = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) { return gpu_.createBuffer(bytes, Storage | VK_BUFFER_USAGE_INDIRECT_BUFFER_BIT, memory, buffer, error); };
    const bool ok = make(&out->head, HeadWords * 4) && make(&out->flow, grid.voxels() * 12) && make(&out->level, grid.voxels() * 4) && make(&out->particles, particles, SceneGpu::Roomy) &&
                    gpu_.createBuffer(ReportWords * 4 * LiquidState::Reports, VK_BUFFER_USAGE_TRANSFER_DST_BIT, SceneGpu::HostMemory, &out->reports, error);
    if (!ok) {
        for (GpuBuffer* buffer : {&out->particles, &out->head, &out->flow, &out->level, &out->reports}) {
            gpu_.destroy(*buffer);
        }
        *out = {};
    }
    return ok;
}
void LiquidSolver::clear(const ComputeRecording& to, LiquidState* state) {
    vkCmdFillBuffer(to.command, state->head.buffer, 0, VK_WHOLE_SIZE, 0);
    vkCmdFillBuffer(to.command, state->flow.buffer, 0, VK_WHOLE_SIZE, 0);
    const float far = 1000.0F;
    std::uint32_t bits = 0;
    std::memcpy(&bits, &far, 4);
    vkCmdFillBuffer(to.command, state->level.buffer, 0, VK_WHOLE_SIZE, bits);
    ComputePrograms::barrier(to.command);
}
bool LiquidSolver::grow(const ComputeRecording& to, const SimulationStep& step, double frameSeconds, LiquidState* state, QString* error) {
    const bool bands = bandOf(step.liquid.solver) > 0.0F; // a splash has more surface than a pool
    if (step.liquid.pour <= 0.0 && !bands) {
        return true;
    }
    const LiquidState::Report known = state->report(to.finished);
    std::int32_t last = 0;
    for (const LiquidState::Sent& sent : state->sent) {
        last = std::max(last, sent.frame > 0 ? sent.step : 0);
    }
    const std::int64_t parts = static_cast<std::int64_t>(last + 1 - known.step) * partsOf(step, state->grid, frameSeconds);
    const std::int64_t most = particlesOf(step.liquid, state->grid, 1e30) * 5 / 4;
    const auto wanted = static_cast<double>(known.particles) * (bands ? 1.3 : 1.0) + static_cast<double>(parts * particlesOf(step.liquid, state->grid, step.liquid.pour * 1.2) + 1024);
    const std::int64_t needed = std::min(static_cast<std::int64_t>(wanted * static_cast<double>(state->spare)), most);
    if (needed <= state->room) {
        return true;
    }
    const auto room = static_cast<std::int32_t>(std::min<std::int64_t>({std::max<std::int64_t>(needed, state->room * 3LL / 2), most, INT32_MAX / 2}));
    GpuBuffer larger;
    if (!gpu_.createBuffer(static_cast<VkDeviceSize>(room) * LiquidParticles::Words * 4, Storage, SceneGpu::Roomy, &larger, error)) {
        return false;
    }
    std::array<VkBufferCopy, LiquidParticles::Words> streams;
    for (std::size_t s = 0; s < streams.size(); ++s) {
        streams[s] = {s * static_cast<VkDeviceSize>(state->room) * 4, s * static_cast<VkDeviceSize>(room) * 4, static_cast<VkDeviceSize>(state->room) * 4};
    }
    ComputePrograms::barrier(to.command);
    vkCmdCopyBuffer(to.command, state->particles.buffer, larger.buffer, static_cast<std::uint32_t>(streams.size()), streams.data());
    ComputePrograms::barrier(to.command);
    gpu_.retire(state->particles, to.frame);
    state->particles = larger;
    state->room = room;
    return true;
}
float LiquidSolver::bandOf(const std::vector<float>& solver) { return at(solver, Band) > 0.0F ? std::clamp(at(solver, Band), 3.0F, 12.0F) : 0.0F; }
int LiquidSolver::wallsOf(float walls, bool sea) {
    constexpr int Closed[4] = {0b111111, 0b110111, 0b000100, 0}; // by LiquidWalls
    return (sea ? 0b1110111 : 0) | Closed[std::clamp(static_cast<int>(std::lround(walls)), 0, 3)];
}
float LiquidSolver::shareOf(const std::vector<float>& solver) {
    const auto edge = static_cast<float>(edgeOf(solver));
    return 1.0F / (edge * edge * edge);
}
std::int32_t LiquidSolver::roomOf(const SimulationStep::Liquid& liquid, const SimulationGrid& grid, float spare) {
    // Of a narrow band what lies near the surface alone; grow() makes room for more.
    const double band = static_cast<double>(bandOf(liquid.solver));
    const double near_ = band > 0.0 ? liquid.skin * (band + 1.0) * static_cast<double>(grid.voxel) : 1e30;
    const double wanted = static_cast<double>(particlesOf(liquid, grid, std::min(liquid.room, near_) * 1.5) + 65536) * static_cast<double>(spare);
    return static_cast<std::int32_t>(std::min(wanted, static_cast<double>(INT32_MAX / 2)));
}
bool LiquidSolver::load(const ComputeRecording& to, const LiquidFrame& frame, LiquidState* state, QString* error) {
    if (!(frame.grid == state->grid) || frame.particles > state->room) {
        *error = QObject::tr("The liquid does not fit its grid.");
        return false;
    }
    clear(to, state);
    constexpr std::size_t Cells = std::size_t(8) * 8 * 8;
    const VkDeviceSize streams = frame.words.size() * 4;
    const VkDeviceSize bricks = frame.bricks.size() * Cells;
    GpuBuffer staging;
    if (!gpu_.createBuffer(HeadWords * 4 + streams + bricks * 16, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, SceneGpu::HostMemory, &staging, error)) {
        return false;
    }
    auto* bytes = static_cast<unsigned char*>(staging.mapped);
    auto* head = reinterpret_cast<std::uint32_t*>(bytes);
    std::fill(head, head + HeadWords, 0U);
    std::copy(frame.counts.begin(), frame.counts.end(), head);
    const std::uint32_t groups = (static_cast<std::uint32_t>(frame.particles) + 255) / 256;
    head[0] = static_cast<std::uint32_t>(frame.particles);
    head[ParticleArguments] = std::min(groups, 256U);
    head[ParticleArguments + 1] = (groups + 255) / 256;
    head[ParticleArguments + 2] = 1;
    const VkBufferCopy whole{0, 0, HeadWords * 4};
    vkCmdCopyBuffer(to.command, staging.buffer, state->head.buffer, 1, &whole);
    std::vector<VkBufferCopy> regions;
    const VkDeviceSize stream = static_cast<VkDeviceSize>(frame.particles) * 4;
    for (std::size_t s = 0; stream > 0 && s < LiquidParticles::Words; ++s) {
        regions.push_back({HeadWords * 4 + s * stream, s * static_cast<VkDeviceSize>(state->room) * 4, stream});
    }
    if (!regions.empty()) {
        std::memcpy(bytes + HeadWords * 4, frame.words.data(), streams);
        vkCmdCopyBuffer(to.command, staging.buffer, state->particles.buffer, static_cast<std::uint32_t>(regions.size()), regions.data());
    }
    if (bricks > 0) { // row by row
        auto* cells = reinterpret_cast<float*>(bytes + HeadWords * 4 + streams);
        std::vector<VkBufferCopy> level;
        regions.clear();
        const std::int32_t across = frame.grid.size[0] / 8;
        const std::int32_t up = frame.grid.size[1] / 8;
        for (std::size_t part = 0; part < 4; ++part) {
            for (std::size_t b = 0; b < frame.bricks.size(); ++b) {
                const std::int32_t brick = frame.bricks[b];
                for (std::size_t row = 0; row < 64; ++row) {
                    const VkDeviceSize x = static_cast<VkDeviceSize>(brick % across) * 8;
                    const VkDeviceSize y = static_cast<VkDeviceSize>(brick / across % up) * 8 + row % 8;
                    const VkDeviceSize z = static_cast<VkDeviceSize>(brick / (across * up)) * 8 + row / 8;
                    const VkDeviceSize cell = x + static_cast<VkDeviceSize>(frame.grid.size[0]) * (y + static_cast<VkDeviceSize>(frame.grid.size[1]) * z);
                    const std::size_t from = (part * frame.bricks.size() + b) * Cells + row * 8;
                    for (std::size_t i = 0; i < 8; ++i) {
                        cells[from + i] = frame.cells[(b * Cells + row * 8 + i) * 4 + part];
                    }
                    const VkDeviceSize source = HeadWords * 4 + streams + from * 4;
                    if (part < 3) {
                        regions.push_back({source, (part * frame.grid.voxels() + cell) * 4, 32});
                    } else {
                        level.push_back({source, cell * 4, 32});
                    }
                }
            }
        }
        vkCmdCopyBuffer(to.command, staging.buffer, state->flow.buffer, static_cast<std::uint32_t>(regions.size()), regions.data());
        vkCmdCopyBuffer(to.command, staging.buffer, state->level.buffer, static_cast<std::uint32_t>(level.size()), level.data());
    }
    ComputePrograms::barrier(to.command);
    gpu_.retire(staging, to.frame);
    return true;
}
void LiquidSolver::report(const ComputeRecording& to, std::int32_t step, LiquidState* state) {
    const std::size_t slot = static_cast<std::size_t>(step) % LiquidState::Reports;
    const VkBufferCopy report{0, slot * ReportWords * 4, ReportWords * 4};
    vkCmdCopyBuffer(to.command, state->head.buffer, state->reports.buffer, 1, &report);
    VkMemoryBarrier toHost{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    toHost.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    toHost.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    vkCmdPipelineBarrier(to.command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &toHost, 0, nullptr, 0, nullptr);
    state->sent[slot] = {to.frame, step};
}
void LiquidSolver::retire(LiquidState& state, std::uint64_t frame) {
    for (GpuBuffer* buffer : {&state.particles, &state.head, &state.flow, &state.level, &state.reports}) {
        gpu_.retire(*buffer, frame);
    }
    state = {};
}
void LiquidSolver::dropScratch(std::uint64_t frame) {
    if (scratch_.frame <= frame) {
        for (GpuBuffer* buffer : {&scratch_.before, &scratch_.work, &scratch_.solid, &scratch_.coefficients, &scratch_.vectors, &scratch_.blocks}) {
            gpu_.retire(*buffer, scratch_.frame);
        }
        scratch_ = {};
    }
}
bool LiquidSolver::ensureScratch(const SimulationGrid& grid, std::uint64_t frame, QString* error) {
    if (!scratch_.blocks.buffer || !std::equal(grid.size, grid.size + 3, scratch_.grid.size)) {
        dropScratch(UINT64_MAX);
        const ScratchSizes sizes(grid);
        const auto make = [&](GpuBuffer* buffer, VkDeviceSize bytes, VkMemoryPropertyFlags memory = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) { return gpu_.createBuffer(bytes, Storage, memory, buffer, error); };
        if (!make(&scratch_.work, sizes.work) || !make(&scratch_.coefficients, sizes.coefficients) || !make(&scratch_.vectors, sizes.vectors) || !make(&scratch_.blocks, sizes.blocks) ||
            !make(&scratch_.before, sizes.before, SceneGpu::Roomy) || !make(&scratch_.solid, sizes.solid, SceneGpu::Roomy)) {
            dropScratch(UINT64_MAX);
            return false;
        }
        scratch_.grid = grid;
        fresh_ = true;
    }
    scratch_.frame = frame;
    return true;
}
const LiquidSolver::Scratch* LiquidSolver::scratch(std::uint64_t frame, const SimulationGrid& grid, QString* error) {
    return ensureScratch(grid, frame, error) ? &scratch_ : nullptr;
}

std::int64_t LiquidSolver::particlesOf(const SimulationStep::Liquid& liquid, const SimulationGrid& grid, double cubicMetres) {
    const int edge = edgeOf(liquid.solver);
    const double each = std::pow(static_cast<double>(grid.voxel) / edge, 3.0);
    const double most = static_cast<double>(grid.voxels()) * edge * edge * edge;
    return static_cast<std::int64_t>(std::min(cubicMetres / each, most));
}
int LiquidSolver::partsOf(const SimulationStep& step, const SimulationGrid& grid, double frameSeconds) {
    const SimulationStep::Liquid& liquid = step.liquid;
    const Vec3 gravity{at(liquid.solver, Gravity), at(liquid.solver, Gravity + 1), at(liquid.solver, Gravity + 2)};
    const float height = std::abs(gravity.x) * static_cast<float>(grid.size[0]) + std::abs(gravity.y) * static_cast<float>(grid.size[1]) + std::abs(gravity.z) * static_cast<float>(grid.size[2]);
    float fastest = 0.0F;
    for (std::size_t i = static_cast<std::size_t>(liquid.firstSource); i < step.emitters.size(); ++i) {
        const float* v = step.emitters[i].direction;
        fastest = std::max(fastest, v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    }
    const float speed = std::sqrt(fastest + 2.0F * height * grid.voxel);
    const int needed = static_cast<int>(std::ceil(speed * static_cast<float>(frameSeconds) / (grid.voxel * CellsAPart)));
    const float ripples = std::sqrt(Ripples * std::max(at(liquid.solver, Tension), 0.0F) / (std::max(at(liquid.solver, Density), 1.0F) * grid.voxel * grid.voxel * grid.voxel));
    const int followed = static_cast<int>(std::ceil(std::min(ripples * static_cast<float>(frameSeconds), 1000.0F)));
    return std::clamp(std::max({static_cast<int>(std::lround(at(liquid.solver, Substeps))), needed, followed}), 1, MostParts);
}

// --- steps ------------------------------------------------------------------------------

void LiquidSolver::solvePressure(Recorder& run, const Push& base, int rounds, float rest) {
    int grids = 1;
    for (int longest = std::max({base.size[0], base.size[1], base.size[2]}); longest > 8 && grids < Grids; longest = (longest + 1) / 2) {
        ++grids;
    }
    Push push = base;
    const auto grid = [](int g) { return GridArguments + 4 * g; };
    push.number = grids;
    run.over(Start, push, 1);
    for (int g = 1; g < grids; ++g) {
        push.number = g;
        run.indirect(Coarsen, push, grid(g));
    }
    enum Neighbours { Kept, First, Corrected };
    const auto relax = [&](int g, int colour, Neighbours from, bool product) {
        push.number = g;
        push.a[0] = static_cast<float>(colour);
        push.a[1] = static_cast<float>(from);
        push.a[2] = product ? 1.0F : 0.0F;
        run.indirect(Relax, push, grid(g));
    };
    const auto scalar = [&](int which) {
        push.number = which;
        push.a[0] = rest;
        run.indirect(Sum, push, grid(Grids));
        run.over(Scalar, push, 1);
    };
    // z = M r. As many rounds up as down and in the mirrored order: M is symmetric.
    const auto precondition = [&]() {
        for (int g = 0; g + 1 < grids; ++g) {
            relax(g, 1, First, false);
            push.number = g + 1;
            run.indirect(Restrict, push, grid(g == 0 ? 0 : g + 1));
        }
        if (grids > 1) {
            push.number = grids - 1;
            run.indirect(Solve, push, grid(Grids + 1));
        }
        for (int i = 1; i < 13 && grids == 1; ++i) {
            relax(0, i & 1, i == 1 ? First : Kept, i == 12);
        }
        for (int g = grids - 2; g >= 0; --g) {
            relax(g, 1, Corrected, false);
            relax(g, 0, Kept, g == 0);
        }
    };
    precondition();
    scalar(0);
    push.number = 0;
    run.indirect(Turn, push, grid(0));
    for (int round = 0; round < rounds; ++round) {
        push.number = 0;
        run.indirect(Apply, push, grid(0));
        scalar(1);
        push.number = 0;
        run.indirect(Advance, push, grid(0));
        precondition();
        scalar(2);
        push.number = 0;
        run.indirect(Turn, push, grid(0));
    }
}

bool LiquidSolver::prepare(const ComputeRecording& to, const std::vector<ComputeBinding>& tables, const LiquidState& state, VkDescriptorSet* set, QString* error) {
    for (std::size_t p = 0; p < Programs; ++p) {
        if (!programs_.prepare(p, error)) {
            return false;
        }
    }
    if (!ensureScratch(state.grid, to.frame, error)) {
        return false;
    }
    std::vector<ComputeBinding> bindings = tables;
    for (const GpuBuffer* buffer : std::initializer_list<const GpuBuffer*>{&state.particles, &state.head, &state.flow, &state.level, &scratch_.before, &scratch_.work, &scratch_.solid, &scratch_.coefficients,
                                    &scratch_.vectors, &scratch_.blocks}) {
        bindings.push_back(ComputeBinding::of(*buffer));
    }
    bindings.push_back(sea_.binding());
    if (!programs_.bind(to, 0, bindings, set, error)) {
        return false;
    }
    if (std::exchange(fresh_, false)) {
        const float far = 1000.0F;
        std::uint32_t bits = 0;
        std::memcpy(&bits, &far, 4);
        vkCmdFillBuffer(to.command, scratch_.solid.buffer, 0, VK_WHOLE_SIZE, bits);
        vkCmdFillBuffer(to.command, scratch_.before.buffer, 0, VK_WHOLE_SIZE, 0);
        vkCmdFillBuffer(to.command, scratch_.vectors.buffer, 0, VK_WHOLE_SIZE, 0);
    }
    ComputePrograms::barrier(to.command);
    return true;
}

LiquidSolver::Push LiquidSolver::pushOf(const SimulationStep& step, const LiquidState& state, double frameSeconds, int parts) {
    const SimulationStep::Liquid& liquid = step.liquid;
    const std::vector<float>& v = liquid.solver;
    const SimulationGrid& grid = state.grid;
    Push base{};
    base.origin[0] = grid.origin.x;
    base.origin[1] = grid.origin.y;
    base.origin[2] = grid.origin.z;
    base.origin[3] = grid.voxel;
    std::copy(grid.size, grid.size + 3, base.size);
    base.size[3] = state.room;
    const std::array<std::int32_t, 3> inner = liquidCellsOf(v, grid.voxel);
    std::copy(inner.begin(), inner.end(), base.inner);
    base.range[0] = liquid.firstForce;
    base.range[1] = liquid.forces;
    base.range[2] = liquid.firstCollider;
    base.range[3] = liquid.colliders;
    base.dt = static_cast<float>(frameSeconds / parts);
    base.frame = static_cast<float>(frameSeconds);
    base.band = bandOf(v);
    base.walls = wallsOf(at(v, Walls), !liquid.ocean.empty());
    return base;
}

// A bit for every place in a cell that has a particle.
void LiquidSolver::mask(Recorder& run, const Push& base, int edge) {
    const VkDeviceSize cells = static_cast<VkDeviceSize>(base.size[0]) * static_cast<VkDeviceSize>(base.size[1]) * static_cast<VkDeviceSize>(base.size[2]);
    vkCmdFillBuffer(run.command(), scratch_.work.buffer, cells * 24, cells * 8, 0);
    ComputePrograms::barrier(run.command());
    Push push = base;
    push.number = 0;
    push.a[0] = static_cast<float>(edge);
    run.particles(Mask, push);
}

// What the sources give: those that fill once, or those that pour.
void LiquidSolver::pour(Recorder& run, const SimulationStep& step, const Push& base, int seed, bool once) {
    const SimulationStep::Liquid& liquid = step.liquid;
    const std::vector<float>& v = liquid.solver;
    const Vec3 origin{base.origin[0], base.origin[1], base.origin[2]};
    const int edge = edgeOf(v);
    for (std::size_t i = 0; i < liquid.once.size(); ++i) {
        if ((liquid.once[i] != 0) != once) {
            continue;
        }
        Push push = base.with(seed + static_cast<std::int32_t>(i), {static_cast<float>(edge), at(v, Gravity) * base.dt * 0.5F, at(v, Gravity + 1) * base.dt * 0.5F, at(v, Gravity + 2) * base.dt * 0.5F});
        SimulationGrid grid;
        grid.origin = origin;
        grid.voxel = base.origin[3];
        std::copy(base.size, base.size + 3, grid.size);
        std::array<std::int32_t, 3> first{};
        std::array<std::int32_t, 3> last{};
        const bool any = cellsRound(step, static_cast<std::size_t>(liquid.firstSource) + i, grid, &first, &last);
        std::uint32_t groups[3];
        for (std::size_t axis = 0; axis < 3; ++axis) {
            push.a[5 + axis] = static_cast<float>(first[axis]);
            groups[axis] = static_cast<std::uint32_t>((last[axis] - first[axis] + 3) / 4);
        }
        push.a[4] = static_cast<float>(liquid.firstSource + static_cast<std::int32_t>(i));
        if (any) {
            run.over(Emit, push, groups[0], groups[1], groups[2]);
            run.over(Arguments, base.with(0), 1);
            mask(run, base, edge);
            if (!once) {
                run.particles(Drive, push);
            }
        }
    }
}

// Which blocks have liquid near them, and from the particles to their cells.
void LiquidSolver::gather(Recorder& run, const SimulationStep& step, const Push& base) {
    const int edge = edgeOf(step.liquid.solver);
    const auto edges = static_cast<float>(edge);
    const auto blocks = static_cast<std::uint32_t>(base.size[0] / 8 * (base.size[1] / 8) * (base.size[2] / 8));
    const std::uint32_t blockGroups = (blocks + 255) / 256;
    const auto with = [&base](int number, std::initializer_list<float> a = {}) { return base.with(number, a); };
    vkCmdFillBuffer(run.command(), scratch_.blocks.buffer, static_cast<VkDeviceSize>(blocks) * 4, static_cast<VkDeviceSize>(blocks) * 4, 0);
    ComputePrograms::barrier(run.command());
    run.particles(Mask, with(1));
    if (base.band > 0.0F) {
        run.over(Mark, base, static_cast<std::uint32_t>(base.size[0] / 4), static_cast<std::uint32_t>(base.size[1] / 4), static_cast<std::uint32_t>(base.size[2] / 4));
    }
    run.over(Active, base, blockGroups);
    run.over(List, with(0), 1);
    run.over(List, with(1), blockGroups);

    run.blocks(Clear, base);
    if (step.liquid.colliders > 0) {
        run.blocks(Solid, base);
    }
    if (base.band > 0.0F) {
        run.blocks(Carry, base);
    }
    run.particles(Scatter, base);
    run.blocks(Combine, with(0, {edges * edges * edges}));
    const int depth = (static_cast<int>(base.band) + 3) / 2;
    for (int i = 0; i < depth; ++i) {
        run.blocks(Deepen, with(0));
        run.blocks(Deepen, with(1, {i + 1 == depth ? 0.5F : 0.0F}));
    }
}

bool LiquidSolver::seaAt(const ComputeRecording& to, const SimulationStep::Liquid& liquid, const LiquidState& state, double seconds, QString* error) {
    const bool there = !liquid.ocean.empty();
    return sea_.record(to, there ? &liquid.ocean : nullptr, seconds, there ? OceanWaves::blendOf(liquid.ocean, liquid.solver, state.grid.voxel) : 0.0F, error);
}

bool LiquidSolver::fill(const ComputeRecording& to, const SimulationStep& step, const std::vector<ComputeBinding>& tables, double frameSeconds, LiquidState* state, QString* error) {
    VkDescriptorSet set = VK_NULL_HANDLE;
    if (!seaAt(to, step.liquid, *state, 0.0, error) || !prepare(to, tables, *state, &set, error)) {
        return false;
    }
    Recorder run(programs_, to.command, set, state->head.buffer);
    Push base = pushOf(step, *state, frameSeconds, partsOf(step, state->grid, frameSeconds));
    base.ended = 1.0F;
    run.over(Arguments, base, 1);
    mask(run, base, edgeOf(step.liquid.solver));
    pour(run, step, base, 0, true);
    gather(run, step, base);
    report(to, 0, state);
    return true;
}

bool LiquidSolver::advance(const ComputeRecording& to, const SimulationStep& step, const std::vector<ComputeBinding>& tables, const Moment& now, LiquidState* state,
                           QString* error) {
    const SimulationStep::Liquid& liquid = step.liquid;
    const std::vector<float>& v = liquid.solver;
    VkDescriptorSet set = VK_NULL_HANDLE;
    if (!seaAt(to, liquid, *state, now.seconds, error) || !prepare(to, tables, *state, &set, error)) {
        return false;
    }
    Recorder run(programs_, to.command, set, state->head.buffer);

    const SimulationGrid& grid = state->grid;
    const int parts = partsOf(step, grid, now.frameSeconds);
    const double dt = now.frameSeconds / parts;
    const int edge = edgeOf(v);
    const float density = std::max(at(v, Density), 1.0F);
    const float h = grid.voxel;
    const auto step32 = static_cast<float>(dt);
    const float spread = std::max(at(v, Viscosity), 0.0F) / density * step32 / (h * h);
    // As strong as the step can follow (Brackbill).
    const float tension = std::min(std::max(at(v, Tension), 0.0F), density * h * h * h / (Ripples * step32 * step32)) * step32 / (density * h * h);
    const float vorticity = std::max(at(v, Vorticity), 0.0F);
    const bool solids = liquid.colliders > 0;
    Push base = pushOf(step, *state, now.frameSeconds, parts);

    for (int part = 0; part < parts; ++part) {
        base.time = static_cast<float>(now.seconds + part * dt);
        base.begun = static_cast<float>(part) / static_cast<float>(parts);
        base.ended = static_cast<float>(part + 1) / static_cast<float>(parts);
        const auto with = [&base](int number, std::initializer_list<float> a = {}) { return base.with(number, a); };
        const auto edges = static_cast<float>(edge);

        // What is new; the sea is where it will be.
        if (!liquid.ocean.empty() && !seaAt(to, liquid, *state, now.seconds + (part + 1) * dt, error)) {
            return false;
        }
        run.over(Arguments, with(0), 1);
        mask(run, base, edge);
        const std::int32_t seed = (now.step * MostParts + part) * 64;
        pour(run, step, base, seed, false);
        gather(run, step, base);

        if (base.band > 0.0F) { // what gets into the band from below
            run.over(Arguments, with(3), 1);
            run.blocks(Weigh, with(0, {edges * edges * edges}));
            run.over(Arguments, with(4, {edges * edges * edges}), 1);
            run.blocks(Seed, with(seed + 63, {edges * edges * edges}));
            run.over(Arguments, with(0), 1);
        }

        // Particles drift together and apart. Moved, not pushed: that adds no speed.
        const auto joints = [&](bool spreads) { return with(0, {edges * edges * edges, tension, spreads ? 1.0F : 0.0F}); };
        const auto solve = [&](bool spreads) {
            vkCmdFillBuffer(to.command, scratch_.coefficients.buffer, 0, VK_WHOLE_SIZE, 0);
            ComputePrograms::barrier(to.command);
            run.blocks(Build, joints(spreads));
            solvePressure(run, base, spreads ? SpreadRounds : FlowRounds, spreads ? SpreadRest : FlowRest);
            run.blocks(Project, joints(spreads));
        };
        if (at(v, Spacing) >= 0.5F) {
            solve(true);
            run.particles(Spread, base);
        }

        if (!liquid.ocean.empty()) { // before gravity: the pressure takes that on
            run.blocks(Sea, base);
        }
        if (vorticity > 0.0F) {
            run.blocks(Curl, base);
        }
        run.blocks(Force, with(0, {at(v, Gravity), at(v, Gravity + 1), at(v, Gravity + 2), vorticity}));
        run.blocks(Extend, with(1));
        run.blocks(Extend, with(2));
        if (spread > 1e-6F) { // implicit: any viscosity is stable
            const float radius = 6.0F * spread / (1.0F + 6.0F * spread);
            const int rounds = std::clamp(static_cast<int>(std::ceil(6.0F * std::sqrt(1.0F + 6.0F * spread))), 6, 240);
            run.blocks(Viscous, with(-1, {spread}));
            float omega = 1.0F;
            for (int i = 0; i < rounds; ++i) {
                omega = i == 0 ? 1.0F : i == 1 ? 1.0F / (1.0F - 0.5F * radius * radius) : 1.0F / (1.0F - 0.25F * radius * radius * omega);
                run.blocks(Viscous, with(i, {spread, omega}));
            }
            run.blocks(Viscous, with(-2, {spread, 0.0F, rounds % 2 == 1 ? 1.0F : 0.0F}));
        }

        // What squeezes it goes.
        if (tension > 0.0F) {
            for (const float stage : {0.0F, 1.0F, 3.0F, 1.0F, 2.0F}) {
                run.blocks(Curve, with(0, {stage, edges * edges * edges}));
            }
        }
        solve(false);
        for (int i = 1; i <= Extensions; ++i) {
            run.blocks(Extend, with(i));
        }
        if (solids) {
            run.blocks(Wall, base);
            run.blocks(Back, base);
        }

        // And back to the particles.
        run.particles(Gather, with(seed + 62, {std::clamp(at(v, Flip), 0.0F, 1.0F), edges * edges * edges}));
        run.particles(Holes, base);
        run.over(Arguments, with(1), 1);
        run.indirect(Move, base, HoleArguments);
        run.over(Arguments, with(2), 1);
    }
    base.number = 0;
    run.over(Arguments, base, 1);

    report(to, now.step + 1, state);
    return true;
}
