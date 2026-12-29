#include "SimulationSolver.h"

#include <QObject>

#include <algorithm>
#include <cmath>
#include <cstring>

namespace {

constexpr VkBufferUsageFlags StateBuffer =
    VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;

// Of the free GPU memory a state's particles take this part at most: a step needs
// two states, some are kept, and the volumes and the picture want room as well.
constexpr std::uint64_t ParticleShare = 8;

} // namespace

SimulationSolver::SimulationSolver(SceneGpu& gpu, VulkanContext::Queue queue)
    : gpu_(gpu), tables_(gpu), particles_(gpu), pager_(gpu, particles_, queue), liquid_(gpu), whitewater_(gpu), grains_(gpu), deformer_(gpu), volumes_(gpu) {}
SimulationSolver::~SimulationSolver() { dropScratch(UINT64_MAX); }

bool SimulationSolver::initialize(QString* error) { return volumes_.initialize(error); }

// --- states -----------------------------------------------------------------

bool SimulationSolver::allocate(const Recording& to, SimulationState* state, QString* error) {
    VkDeviceSize bytes = 0;
    for (ParticleSystem& system : state->systems) {
        system.base = static_cast<std::uint32_t>(bytes / sizeof(std::uint32_t));
        bytes += ParticleChunk::wordsOf(system.capacity) * sizeof(std::uint32_t);
    }
    const std::uint64_t most = pager_.budget().deviceBytes;
    const bool large = bytes > (most > 0 ? most : std::min<std::uint64_t>(gpu_.context().limits().maxStorageBufferRange, gpu_.context().availableDeviceMemory() / ParticleShare));
    // What seems to fit may still not: the particles go page by page then too.
    QString full;
    if (!state->pages && bytes > 0 && (large || !gpu_.createBuffer(bytes, StateBuffer, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &state->particles, &full))) {
        std::vector<std::int32_t> capacities;
        for (const ParticleSystem& system : state->systems) {
            capacities.push_back(system.capacity);
        }
        state->pages = state->store = pager_.create(capacities);
    }
    const bool ok = state->systems.empty() || gpu_.createBuffer(state->systems.size() * sizeof(std::uint32_t), StateBuffer, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &state->counts, error);
    const SimulationGrid liquid = state->liquid.grid;
    const GrainState grains = state->grains;
    const DeformerState deformer = state->deformer;
    if (!ok || (!liquid.isEmpty() && !liquid_.allocate(liquid, state->liquid.room, &state->liquid, error)) ||
        (!grains.isEmpty() && !grains_.allocate(grains.grid, grains.room, grains.bodies, &state->grains, error)) ||
        (!deformer.isEmpty() && !deformer_.allocate(deformer.model, deformer.bodies, &state->deformer, error))) {
        retire(*state, to.frame);
        return false;
    }
    return true;
}

bool SimulationSolver::begin(const Recording& to, const SimulationRecipe& recipe, const SimulationStep& first, const Grids& grids, SimulationState* out, QString* error) {
    *out = {};
    for (const SimulationGrid& grid : grids.volumes) {
        VolumeState& volume = out->volumes.emplace_back();
        volume.grid = grid;
        volume.spare = grids.spare;
    }
    for (const SimulationStep::System& system : first.systems) {
        const auto index = static_cast<std::int32_t>(out->systems.size());
        const bool spawned = system.parent >= 0 || index == first.liquid.whitewater || index == first.grains.system;
        out->systems.push_back({0, system.capacity, 0, 0.0, spawned});
    }
    out->liquid.grid = grids.liquid;
    out->liquid.room = grids.liquid.isEmpty() ? 0 : LiquidSolver::roomOf(first.liquid, grids.liquid, grids.spare);
    out->grains.grid = first.grains.grid;
    out->grains.room = first.grains.system < 0 ? 0 : first.systems[static_cast<std::size_t>(first.grains.system)].capacity;
    out->grains.bodies = first.grains.bodies;
    out->deformer.model = first.deformer.model;
    out->deformer.bodies = static_cast<std::int32_t>(first.deformer.bodies.size());
    if (!allocate(to, out, error)) {
        return false;
    }
    if (!out->liquid.isEmpty()) {
        out->liquid.spare = grids.spare;
        liquid_.clear(to, &out->liquid);
        std::vector<ComputeBinding> tables;
        if (!tables_.upload(first, to.frame, &tables, error) ||
            !liquid_.fill(to, first, tables, 1.0 / std::max(recipe.framesPerSecond, 1.0), &out->liquid, error)) {
            return false;
        }
    }
    if (out->particles.buffer) {
        vkCmdFillBuffer(to.command, out->particles.buffer, 0, VK_WHOLE_SIZE, 0);
    }
    if (out->counts.buffer) {
        vkCmdFillBuffer(to.command, out->counts.buffer, 0, VK_WHOLE_SIZE, 0);
    }
    if (!out->grains.isEmpty()) {
        barrier(to.command);
        out->grains.spare = grids.spare;
        std::vector<ComputeBinding> tables;
        if (!tables_.upload(first, to.frame, &tables, error) || !hold(*out, error) ||
            !grains_.fill(to, first, tables, seenAs(first, *out), &out->grains, error)) {
            return false;
        }
    }
    if (!out->deformer.isEmpty() && !deformer_.load(to, out->deformer.model->start(), first.deformer.bodies, 1.0 / std::max(recipe.framesPerSecond, 1.0), &out->deformer, error)) {
        return false;
    }
    for (std::size_t i = 0; i < out->volumes.size(); ++i) {
        if (!out->volumes[i].isEmpty() && !volumes_.begin(to, first, i, &out->volumes[i], error)) {
            return false;
        }
    }
    barrier(to.command);
    return true;
}

// The grains are shown by particles that lie on the GPU as a whole.
bool SimulationSolver::hold(const SimulationState& state, QString* error) {
    if (!state.particles.buffer) {
        *error = QObject::tr("Sand and snow need all particles in the memory of the GPU: a larger Grain Separation or fewer Most Particles help.");
    }
    return state.particles.buffer != VK_NULL_HANDLE;
}
GranularSolver::Seen SimulationSolver::seenAs(const SimulationStep& step, const SimulationState& state) {
    const ParticleSystem& system = state.systems[static_cast<std::size_t>(step.grains.system)];
    return {state.particles.buffer, system.base, system.capacity};
}

void SimulationSolver::retire(SimulationState& state, std::uint64_t frame) {
    state.pages = state.store = nullptr;
    gpu_.retire(state.particles, frame);
    gpu_.retire(state.counts, frame);
    liquid_.retire(state.liquid, frame);
    grains_.retire(state.grains, frame);
    deformer_.retire(state.deformer, frame);
    for (VolumeState& volume : state.volumes) {
        volumes_.bricks().retire(volume, frame);
    }
}

void SimulationSolver::dropScratch(std::uint64_t frame) {
    if (traces_.frame <= frame) {
        for (GpuBuffer* buffer : {&traces_.ways, &traces_.offsets}) {
            gpu_.retire(*buffer, traces_.frame);
        }
        traces_ = {};
    }
    particles_.dropScratch(frame);
    liquid_.dropScratch(frame);
    liquid_.sea().dropScratch(frame);
    whitewater_.dropScratch(frame);
    grains_.dropScratch(frame);
    deformer_.dropScratch(frame);
    volumes_.dropScratch(frame);
    if (pager_.lastUsed() <= frame) {
        pager_.release();
    }
}

// Buffers for the ways of particles others need, and for counting children.
bool SimulationSolver::ensureTraces(const Recording& to, const SimulationStep& step, QString* error) {
    const VkDeviceSize alignment = std::max<VkDeviceSize>(gpu_.context().limits().minStorageBufferOffsetAlignment, 16);
    VkDeviceSize ways = 0;
    VkDeviceSize offsets = 0;
    traces_.ofSystem.assign(step.systems.size(), {});
    for (std::size_t i = 0; i < step.systems.size(); ++i) {
        const SimulationStep::System& system = step.systems[i];
        traces_.ofSystem[i] = {static_cast<std::uint32_t>(ways / 16), offsets};
        ways += system.traced ? static_cast<VkDeviceSize>(system.capacity) * 32 : 0;
        if (system.parent >= 0) {
            offsets += (ParticleSolver::offsetsBytes(step.systems[static_cast<std::size_t>(system.parent)].capacity) + alignment - 1) / alignment * alignment;
        }
    }
    const auto ensure = [&](GpuBuffer& buffer, VkDeviceSize bytes) {
        if (buffer.size >= bytes) {
            return true;
        }
        gpu_.retire(buffer, traces_.frame);
        return gpu_.createBuffer(bytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &buffer, error);
    };
    traces_.frame = to.frame;
    return ensure(traces_.ways, ways) && ensure(traces_.offsets, offsets);
}

// --- steps ----------------------------------------------------------------------

bool SimulationSolver::advance(const Recording& to, const SimulationRecipe& recipe, const SimulationStep& step, const Pictures& pictures,
                               SimulationState* state, QString* error) {
    std::vector<ComputeBinding> tables;
    if (step.systems.size() != state->systems.size()) {
        *error = QObject::tr("The simulation changed while it ran.");
        return false;
    }
    if (!tables_.upload(step, to.frame, &tables, error)) {
        return false;
    }
    const double frame = 1.0 / std::max(recipe.framesPerSecond, 1.0);
    const double seconds = state->step * frame;
    barrier(to.command);
    return particles(to, step, tables, pictures, seconds, std::clamp(recipe.substeps, 1, 16), frame, state, error) && finishStep(to, recipe, step, tables, state, error);
}

bool SimulationSolver::finishStep(const Recording& to, const SimulationRecipe& recipe, const SimulationStep& step, const std::vector<ComputeBinding>& tables,
                                  SimulationState* state, QString* error) {
    const double frame = 1.0 / std::max(recipe.framesPerSecond, 1.0);
    const double seconds = state->step * frame;
    if (!state->deformer.isEmpty() && !deformer_.advance(to, step, tables, state->volumes, {seconds, frame}, &state->deformer, error)) {
        return false;
    }
    if (!state->liquid.isEmpty() && !step.liquid.solver.empty() &&
        (!liquid_.grow(to, step, frame, &state->liquid, error) || !liquid_.advance(to, step, tables, {state->step, seconds, frame}, &state->liquid, error))) {
        return false;
    }
    for (std::size_t i = 0; i < step.volumes.size() && i < state->volumes.size(); ++i) {
        if (!volumes_.advance(to, step, i, tables, {state->step, seconds, frame}, &state->volumes, error)) {
            return false;
        }
    }
    ++state->step;
    return true;
}

bool SimulationSolver::beginPaged(const Recording& to, const SimulationStep& step, Pictures pictures, PagedStep* out, QString* error) {
    out->pictures = std::move(pictures);
    out->blank = to.blank;
    out->frame = to.frame;
    barrier(to.command);
    return tables_.upload(step, to.frame + 1, &out->tables, error); // they stay until endPaged() was recorded
}
bool SimulationSolver::advancePaged(const PagedStep& paged, const SimulationRecipe& recipe, const SimulationStep& step, SimulationState* state, QString* error) {
    if (step.systems.size() != state->systems.size()) {
        *error = QObject::tr("The simulation changed while it ran.");
        return false;
    }
    if (step.grains.system >= 0 && !hold(*state, error)) {
        return false;
    }
    const double frame = 1.0 / std::max(recipe.framesPerSecond, 1.0);
    ParticlePager::Frame now{step, paged.tables, paged.pictures, state->volumes, volumes_.bricks(), state->counts.buffer, paged.blank, paged.frame,
                             state->step * frame, frame, std::clamp(recipe.substeps, 1, 16)};
    now.whitewater = step.liquid.whitewater >= 0 && !state->liquid.isEmpty() ? &whitewater_ : nullptr;
    now.liquid = &state->liquid;
    now.simulated = state->step;
    return pager_.advance(now, &state->systems, state->store.get(), error);
}
bool SimulationSolver::endPaged(const Recording& to, const SimulationRecipe& recipe, const SimulationStep& step, SimulationState* state, QString* error) {
    std::vector<ComputeBinding> tables;
    if (!tables_.upload(step, to.frame, &tables, error)) {
        return false;
    }
    barrier(to.command);
    return finishStep(to, recipe, step, tables, state, error);
}

bool SimulationSolver::particles(const Recording& to, const SimulationStep& step, const std::vector<ComputeBinding>& tables, const Pictures& pictures,
                                 double seconds, int substeps, double frameSeconds, SimulationState* state, QString* error) {
    if (state->systems.empty()) {
        return true;
    }
    if (!ensureTraces(to, step, error)) {
        return false;
    }
    const std::size_t count = state->systems.size();
    ParticleSolver::Memory memory;
    memory.words = state->particles.buffer;
    memory.born = state->counts.buffer;
    memory.volumes = &state->volumes;
    memory.ways = traces_.ways.buffer;
    std::vector<ParticleSolver::Window> windows(count);
    for (std::size_t i = 0; i < count; ++i) {
        windows[i] = {state->systems[i].base, 0, static_cast<std::uint32_t>(state->systems[i].capacity), traces_.ofSystem[i].ways};
        memory.offsets.push_back(traces_.offsets.buffer ? ComputeBinding::of(traces_.offsets.buffer, traces_.ofSystem[i].offsets) : ComputeBinding());
    }
    ParticleSolver::Bound bound;
    if (!particles_.bind(to, step, tables, pictures, memory, &bound, error)) {
        return false;
    }
    const std::vector<int> levels = ParticleSolver::levelsOf(step);
    const int deepest = *std::max_element(levels.begin(), levels.end());
    for (int part = 0; part < substeps; ++part) {
        if (ParticleSolver::hasCrowds(step)) {
            particles_.clearCrowds(to.command, bound);
            barrier(to.command);
        }
        if (const std::int32_t white = step.liquid.whitewater; white >= 0 && !state->liquid.isEmpty()) {
            const ParticleSystem& system = state->systems[static_cast<std::size_t>(white)];
            const Whitewater::Moment moment{state->step * substeps + part, static_cast<float>(frameSeconds / substeps)};
            Whitewater::Bound foam;
            if (!whitewater_.bind(to, step, tables, state->liquid, state->particles.buffer, state->counts.buffer, &foam, error)) {
                return false;
            }
            whitewater_.count(to.command, foam, moment);
            barrier(to.command);
            whitewater_.place(to.command, foam, moment, {system.base});
            barrier(to.command);
            whitewater_.drive(to.command, foam, moment, {system.base});
            barrier(to.command);
        }
        if (step.grains.system >= 0 && !state->grains.isEmpty()) {
            if (!grains_.advance(to, step, tables, {state->step, seconds, frameSeconds, part, substeps}, seenAs(step, *state), &state->grains, error)) {
                return false;
            }
        }
        std::vector<ParticleSystem> before = state->systems;
        const ParticleSolver::Moment now = ParticleSolver::next(step, seconds, frameSeconds, part, substeps, &state->systems);
        const auto used = [&](std::size_t i) { return static_cast<std::uint32_t>(state->systems[i].used()); };
        for (std::size_t i = 0; i < count; ++i) {
            particles_.gather(to.command, bound, now, i, windows[i], 0, static_cast<std::uint32_t>(before[i].used()));
        }
        if (ParticleSolver::hasCrowds(step)) {
            barrier(to.command);
        }
        for (std::size_t i = 0; i < count; ++i) {
            particles_.emitNew(to.command, bound, now, i, windows[i]);
        }
        barrier(to.command);
        for (int level = 0; level <= deepest; ++level) {
            for (int stage = 0; level > 0 && stage < 3; ++stage) {
                for (std::size_t i = 0; i < count; ++i) {
                    const auto parent = static_cast<std::size_t>(std::max(step.systems[i].parent, 0));
                    if (levels[i] != level || used(parent) == 0) {
                        continue;
                    }
                    if (stage == 0) {
                        particles_.count(to.command, bound, now, i, windows[parent], 0, used(parent));
                    } else if (stage == 1) {
                        particles_.sum(to.command, bound, now, i, used(parent));
                    } else {
                        particles_.place(to.command, bound, now, i, windows[i], windows[parent], 0, used(parent));
                    }
                }
                barrier(to.command);
            }
            for (std::size_t i = 0; i < count; ++i) {
                if (levels[i] == level) {
                    particles_.move(to.command, bound, now, i, windows[i], 0, used(i));
                }
            }
            barrier(to.command);
        }
        if (!inject(to, step, now.dt, windows, state, error)) {
            return false;
        }
    }
    return true;
}

bool SimulationSolver::inject(const Recording& to, const SimulationStep& step, float dt, const std::vector<ParticleSolver::Window>& windows, SimulationState* state,
                              QString* error) {
    VolumeBricks& bricks = volumes_.bricks();
    for (std::size_t v = 0; v < step.volumes.size() && v < state->volumes.size(); ++v) {
        const VolumeState& volume = state->volumes[v];
        for (const SimulationStep::Injection& from : step.volumes[v].injections) {
            const ParticleSystem& system = state->systems[static_cast<std::size_t>(from.system)];
            const ParticleSolver::Window& window = windows[static_cast<std::size_t>(from.system)];
            const auto used = static_cast<std::uint32_t>(system.used());
            if (used == 0 || volume.isEmpty()) {
                continue;
            }
            ParticleSolver::Injecting injecting{&from, &volume, 0, VK_NULL_HANDLE};
            if (!bricks.begin(to, volume, error) || !particles_.bindInjection(to, state->particles.buffer, traces_.ways.buffer, bricks.marks(), &injecting, error)) {
                return false;
            }
            particles_.clearGathered(to.command, injecting);
            particles_.mark(to.command, injecting, dt, window, system.capacity, 0, used);
            if (!bricks.update(to, volume, false, error)) {
                return false;
            }
            particles_.splat(to.command, injecting, dt, window, system.capacity, 0, used);
            barrier(to.command);
            particles_.pour(to.command, injecting, dt);
            barrier(to.command);
        }
    }
    return true;
}
