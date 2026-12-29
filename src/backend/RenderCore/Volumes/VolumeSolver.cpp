#include "VolumeSolver.h"

#include <QObject>

#include <algorithm>
#include <cmath>
#include <cstddef>

namespace {

constexpr float Relaxation = 1.92F; // of the pressure: for some 100 cells across
constexpr std::uint32_t LightGroup = 8;

// The bricks something between `low` and `high` of its space reaches, now and a frame
// earlier, and `margin` metres round it. False: none.
bool boxOf(const float* world, const float* before, const std::array<float, 3>& low, const std::array<float, 3>& high, float margin, const SimulationGrid& grid,
           VolumeBricks::Box* box) {
    const float origin[3] = {grid.origin.x, grid.origin.y, grid.origin.z};
    const float brick = grid.voxel * static_cast<float>(VolumeState::Brick);
    bool any = true;
    for (std::size_t axis = 0; axis < 3; ++axis) {
        float from = 1e30F;
        float until = -1e30F;
        for (int corner = 0; corner < 16; ++corner) {
            const float* matrix = corner < 8 ? world : before;
            float at = matrix[12 + axis];
            for (std::size_t part = 0; part < 3; ++part) {
                at += matrix[part * 4 + axis] * ((corner >> part & 1) != 0 ? high[part] : low[part]);
            }
            from = std::min(from, at);
            until = std::max(until, at);
        }
        const auto last = static_cast<float>(grid.size[axis] / VolumeState::Brick);
        box->low[axis] = static_cast<std::int32_t>(std::floor(std::clamp((from - margin - origin[axis]) / brick, 0.0F, last)));
        box->high[axis] = static_cast<std::int32_t>(std::floor(std::clamp((until + margin - origin[axis]) / brick, -1.0F, last - 1.0F)));
        any = any && box->high[axis] >= box->low[axis];
    }
    return any;
}
void rangeOf(const FieldRecord& field, std::array<float, 3>* low, std::array<float, 3>* high) {
    for (std::size_t axis = 0; axis < 3; ++axis) {
        (*low)[axis] = field.origin[axis];
        (*high)[axis] = field.origin[axis] + field.origin[3] * static_cast<float>(field.size[axis]);
    }
}
// The bricks all sources reach and all obstacles that push the air.
std::vector<VolumeBricks::Box> boxesOf(const SimulationStep& step, const SimulationStep::Volume& volume, const SimulationGrid& grid, const VolumeSolver::Time& time, std::uint64_t* bricks) {
    std::vector<VolumeBricks::Box> boxes;
    std::array<float, 3> low{};
    std::array<float, 3> high{};
    VolumeBricks::Box box;
    for (std::int32_t s = 0; s < volume.sources; ++s) {
        const SourceRecord& source = step.sources[static_cast<std::size_t>(volume.firstSource + s)];
        if (source.shape[3] == SourceRecord::Front) {
            const double from = (time.seconds - source.amounts[0]) * source.amounts[1];
            const double until = from + time.frame * source.amounts[1];
            if (until <= 0.0 || from - source.shape[1] >= source.shape[2]) {
                continue; // not yet, or gone
            }
            const auto radius = static_cast<float>(std::min(until, static_cast<double>(source.shape[2]))) + source.shape[1];
            low.fill(-radius);
            high.fill(radius);
        } else {
            for (std::size_t axis = 0; axis < 3; ++axis) {
                low[axis] = -0.5F * source.shape[axis];
                high[axis] = 0.5F * source.shape[axis];
            }
        }
        if (source.shape[3] == 2.0F) {
            rangeOf(step.fields[static_cast<std::size_t>(source.kind[0])], &low, &high);
        }
        if (boxOf(source.world, source.before, low, high, 0.5F * std::max(source.amounts[3], grid.voxel) + grid.voxel, grid, &box)) {
            boxes.push_back(box);
        }
    }
    for (std::int32_t o = 0; o < volume.obstacles; ++o) {
        const ColliderRecord& obstacle = step.colliders[static_cast<std::size_t>(volume.firstObstacle + o)];
        const bool moves = obstacle.kind[3] >= 0 || !std::equal(obstacle.world, obstacle.world + 16, obstacle.before);
        if (!moves || obstacle.surface[VolumeCollisionValues::Push] == 0.0F || obstacle.kind[0] != static_cast<std::int32_t>(ColliderKind::Field)) {
            continue;
        }
        rangeOf(step.fields[static_cast<std::size_t>(obstacle.kind[2])], &low, &high);
        if (boxOf(obstacle.world, obstacle.before, low, high, static_cast<float>(VolumeState::Brick) * grid.voxel, grid, &box)) {
            boxes.push_back(box);
        }
    }
    *bricks = 0;
    for (const VolumeBricks::Box& b : boxes) {
        *bricks += static_cast<std::uint64_t>(b.high[0] - b.low[0] + 1) * static_cast<std::uint64_t>(b.high[1] - b.low[1] + 1) * static_cast<std::uint64_t>(b.high[2] - b.low[2] + 1);
    }
    return boxes;
}

} // namespace

struct VolumeSolver::Push { // Shaders/volume.comp
    float origin[4];
    std::int32_t size[4];
    float dt, time;
    std::int32_t firstSource, sources, firstObstacle, obstacles, closedFloor;
    float frame;
    float a[14];
};
struct VolumeSolver::DetailPush { // Shaders/volume_detail.comp
    float origin[4];
    std::int32_t fine[4];
    std::int32_t coarse[4];
    float dt, time, strength, roughness, evolution, keep;
    std::int32_t octaves;
    std::int32_t last;
};

std::vector<ComputePrograms::Layout> VolumeSolver::layouts() {
    static_assert(sizeof(Push) <= 128 && sizeof(DetailPush) <= 128, "Vulkan guarantees 128 bytes");
    constexpr VkDescriptorType Buffer = VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
    constexpr VkDescriptorType Sampled = VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER;
    constexpr VkDescriptorType Image = VK_DESCRIPTOR_TYPE_STORAGE_IMAGE;
    std::vector<VkDescriptorType> solving(SimulationTables::Count, Buffer);
    solving.insert(solving.end(), {Sampled, Sampled, Sampled, Image, Image, Image, Sampled, Buffer});
    return {{solving, sizeof(Push)}, {{Sampled, Sampled, Sampled, Sampled, Sampled, Sampled, Image, Buffer, Buffer}, sizeof(DetailPush)}};
}

VolumeSolver::VolumeSolver(SceneGpu& gpu)
    : gpu_(gpu), tables_(gpu), bricks_(gpu),
      programs_(gpu, layouts(),
                {{"volume.comp.carry", Solving}, {"volume.comp.correct", Solving}, {"volume.comp.feed", Solving}, {"volume.comp.curl", Solving}, {"volume.comp.force", Solving},
                 {"volume.comp.diverge", Solving}, {"volume.comp.press", Solving}, {"volume.comp.project", Solving}, {"volume.comp.light", Solving},
                 {"volume_detail.comp.want", Detailing}, {"volume_detail.comp.drift", Detailing}, {"volume_detail.comp.sharpen", Detailing},
                 {"volume_detail.comp.mean", Detailing}, {"volume_detail.comp.match", Detailing}}) {}
VolumeSolver::~VolumeSolver() {
    dropScratch(UINT64_MAX);
    if (smooth_) vkDestroySampler(gpu_.device(), smooth_, nullptr);
}

bool VolumeSolver::initialize(QString* error) {
    if (smooth_) {
        return true;
    }
    const VkFormatFeatureFlags field = VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT | VK_FORMAT_FEATURE_SAMPLED_IMAGE_FILTER_LINEAR_BIT;
    if (!gpu_.offers(VolumeBricks::FieldFormat, field) || !gpu_.offers(VolumeBricks::NumberFormat, field)) {
        *error = QObject::tr("The GPU cannot simulate volumes.");
        return false;
    }
    VkSamplerCreateInfo sampler{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    sampler.magFilter = sampler.minFilter = VK_FILTER_LINEAR;
    sampler.addressModeU = sampler.addressModeV = sampler.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    return SceneGpu::check(vkCreateSampler(gpu_.device(), &sampler, nullptr, &smooth_), "vkCreateSampler", error);
}

void VolumeSolver::dropScratch(std::uint64_t frame) {
    for (auto it = scratch_.begin(); it != scratch_.end();) {
        if (it->frame > frame) {
            ++it;
            continue;
        }
        for (GpuImage* image : {&it->spare, &it->guess, &it->divergence}) {
            gpu_.retire(*image, it->frame);
        }
        it = scratch_.erase(it);
    }
    bricks_.dropScratch(frame);
}

VolumeSolver::Scratch* VolumeSolver::scratchOf(const ComputeRecording& to, std::int32_t room, bool flows, QString* error) {
    auto found = std::find_if(scratch_.begin(), scratch_.end(), [room](const Scratch& s) { return s.room == room; });
    if (found == scratch_.end()) {
        // A volume that grows leaves one behind for every size it had.
        const std::uint64_t needed = static_cast<std::uint64_t>(room) * VolumeState::Brick * VolumeState::Brick * VolumeState::Brick * (flows ? 20 : 16);
        if (gpu_.context().availableDeviceMemory() / 4 < needed && to.frame > 0) {
            dropScratch(to.frame - 1);
        }
        scratch_.push_front({});
        found = scratch_.begin();
        found->room = room;
    }
    found->frame = to.frame;
    std::vector<VkImage> made;
    const auto ensure = [&](GpuImage& image, VkFormat format, bool roomy) {
        if (image) {
            return true;
        }
        if (!bricks_.createAtlas(room, format, roomy, &image, error)) {
            return false;
        }
        made.push_back(image.image);
        return true;
    };
    // Every round of the pressure reads the divergence: over the bus that would take seconds.
    const bool ok = (!flows || ensure(found->divergence, VolumeBricks::NumberFormat, false)) && ensure(found->spare, VolumeBricks::FieldFormat, true) &&
                    ensure(found->guess, VolumeBricks::FieldFormat, true);
    if (!made.empty()) { // the first place of each has to be empty: nothing writes there
        VolumeBricks::makeReady(to.command, made);
        const VkClearColorValue nothing{};
        const VkImageSubresourceRange all{VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
        for (VkImage image : made) {
            vkCmdClearColorImage(to.command, image, VK_IMAGE_LAYOUT_GENERAL, &nothing, 1, &all);
        }
        ComputePrograms::barrier(to.command);
    }
    return ok ? &*found : nullptr;
}

bool VolumeSolver::begin(const ComputeRecording& to, const SimulationStep& first, std::size_t index, VolumeState* state, QString* error) {
    const SimulationStep::Volume& volume = first.volumes[index];
    std::uint64_t fed = 0;
    const std::shared_ptr<const VolumeFrame> loaded = volume.load ? volume.load() : nullptr;
    if (loaded) {
        state->room = VolumeState::Layer; // load() knows how much
    } else {
        boxesOf(first, volume, state->grid, {}, &fed);
        state->room = VolumeBricks::roomOf(state->grid, fed, state->spare);
    }
    if (!bricks_.allocate(to, volume.guide < 0, state, error)) {
        return false;
    }
    bricks_.clear(to, *state);
    if (loaded && !bricks_.load(to, *loaded, state, error)) {
        return false;
    }
    state->file = loaded ? volume.file : 0;
    return true;
}

bool VolumeSolver::advance(const ComputeRecording& to, const SimulationStep& step, std::size_t index, const std::vector<ComputeBinding>& tables, const Time& time,
                           std::vector<VolumeState>* all, QString* error) {
    const SimulationStep::Volume& volume = step.volumes[index];
    VolumeState& state = (*all)[index];
    if (volume.load) {
        if (state.file == volume.file) {
            return true; // a cloud that stands still
        }
        const std::shared_ptr<const VolumeFrame> loaded = volume.load();
        if (loaded && !bricks_.load(to, *loaded, &state, error)) {
            return false;
        }
        state.file = loaded ? volume.file : state.file;
        return true;
    }
    if (volume.solver.empty() || state.isEmpty()) {
        return true; // its file is missing
    }
    const bool ok = volume.guide >= 0 ? refine(to, step, index, time, (*all)[static_cast<std::size_t>(volume.guide)], &state, error)
                                      : solve(to, step, index, tables, time, &state, error);
    if (!ok || !bricks_.see(to, state, error)) {
        return false;
    }
    bricks_.report(to, time.step + 1, &state);
    return true;
}

bool VolumeSolver::run(const ComputeRecording& to, Program program, const Push& push, const std::vector<ComputeBinding>& tables, const VolumeState& state, const Fields& fields,
                       const std::array<std::uint32_t, 3>& groups, QString* error) {
    std::vector<ComputeBinding> bindings = tables;
    for (const VkImageView view : {fields.velocity, fields.scalars, fields.guess}) {
        bindings.push_back(ComputeBinding::sampled(smooth_, view));
    }
    for (const VkImageView view : {fields.out, fields.pressure, fields.divergence}) {
        bindings.push_back(ComputeBinding::stored(view));
    }
    bindings.push_back(ComputeBinding::sampled(smooth_, state.table.view));
    bindings.push_back(ComputeBinding::of(state.bricks));
    VkDescriptorSet set = VK_NULL_HANDLE;
    if (!programs_.prepare(program, error) || !programs_.bind(to, Solving, bindings, &set, error)) {
        return false;
    }
    const int rounds = program == Press ? push.size[3] * 2 : 1; // the pressure: every iteration both colours
    Push values = push;
    for (int round = 0; round < rounds; ++round) {
        if (program == Press) {
            values.size[3] = round & 1;
        }
        if (groups[0] > 0) {
            programs_.dispatch(to.command, program, set, &values, groups[0], groups[1], groups[2]);
        } else {
            programs_.dispatchIndirect(to.command, program, set, &values, state.bricks.buffer, offsetof(VolumeBricks::Head, all));
        }
        ComputePrograms::barrier(to.command);
    }
    return true;
}

bool VolumeSolver::solve(const ComputeRecording& to, const SimulationStep& step, std::size_t index, const std::vector<ComputeBinding>& tables, const Time& time,
                         VolumeState* state, QString* error) {
    using namespace SolverValues;
    const SimulationStep::Volume& volume = step.volumes[index];
    std::uint64_t fed = 0;
    const std::vector<VolumeBricks::Box> boxes = boxesOf(step, volume, state->grid, time, &fed);
    if (!bricks_.grow(to, fed, state, error)) {
        return false;
    }
    Scratch* scratch = scratchOf(to, state->room, true, error);
    if (!scratch) {
        return false;
    }
    const std::vector<float>& v = volume.solver;
    const int substeps = std::clamp(static_cast<int>(std::lround(v[Substeps])), 1, 8);
    const int iterations = std::clamp(static_cast<int>(std::lround(v[Iterations])), 4, 400);
    const double dt = time.frame / substeps;
    Push base{};
    base.origin[0] = state->grid.origin.x;
    base.origin[1] = state->grid.origin.y;
    base.origin[2] = state->grid.origin.z;
    base.origin[3] = state->grid.voxel;
    std::copy(state->grid.size, state->grid.size + 3, base.size);
    base.dt = static_cast<float>(dt);
    base.firstSource = volume.firstSource;
    base.sources = volume.sources;
    base.firstObstacle = volume.firstObstacle;
    base.obstacles = volume.obstacles;
    base.closedFloor = v[Floor] >= 0.5F ? 1 : 0;
    base.frame = static_cast<float>(time.frame);
    float edge = 0.0F; // more confinement next to obstacles
    for (std::int32_t i = 0; i < volume.obstacles; ++i) {
        edge = std::max(edge, step.colliders[static_cast<std::size_t>(volume.firstObstacle + i)].surface[VolumeCollisionValues::Edge]);
    }
    const auto pass = [&](Program program, const Push& push, VkImageView guess, const GpuImage& out) {
        return run(to, program, push, tables, *state, {state->velocity.view, state->scalars.view, guess, out.view, state->pressure.view, scratch->divergence.view}, {0, 0, 0}, error);
    };
    // A guess, its correction, and the new field in the place of the old one.
    const auto carry = [&](GpuImage& field, GpuImage& spare, bool velocities) {
        Push push = base;
        push.size[3] = velocities ? 1 : 0;
        // The guess is written while the binding for it names something else.
        if (!pass(Carry, push, field.view, scratch->guess) || !pass(Correct, push, scratch->guess.view, spare)) {
            return false;
        }
        std::swap(field, spare);
        return true;
    };
    for (int sub = 0; sub < substeps; ++sub) {
        base.time = static_cast<float>(time.seconds + sub * dt);
        if (!bricks_.begin(to, *state, error) || !bricks_.keep(to, *state, dt, error) || !bricks_.ask(to, *state, boxes, error) ||
            !bricks_.update(to, *state, true, error) || !carry(state->velocity, scratch->spare, true)) {
            return false;
        }
        Push force = base;
        const float forces[8] = {v[Buoyancy], v[Weight], v[Vorticity], v[Turbulence], v[TurbulenceFrequency], v[Wind], v[Wind + 1], v[Wind + 2]};
        std::copy(forces, forces + 8, force.a);
        force.a[8] = edge;
        force.a[9] = static_cast<float>(volume.firstForce);
        force.a[10] = static_cast<float>(volume.forces);
        if ((v[Vorticity] > 0.0F && !pass(Curl, base, state->scalars.view, scratch->guess)) || !pass(Force, force, scratch->guess.view, scratch->spare)) {
            return false;
        }
        std::swap(state->velocity, scratch->spare);
        Push press = base;
        press.size[3] = iterations;
        press.a[0] = Relaxation;
        if (!pass(Diverge, base, scratch->guess.view, scratch->spare) || !pass(Press, press, scratch->guess.view, scratch->spare) ||
            !pass(Project, base, scratch->guess.view, scratch->spare)) {
            return false;
        }
        std::swap(state->velocity, scratch->spare);
        Push feed = base;
        const float rates[5] = {v[Dissipation], v[Cooling], v[Burn], v[Soot], v[Heat]};
        std::copy(rates, rates + 5, feed.a);
        // Smoke that may leave the size hardly ever gets to a side.
        feed.a[5] = v[Expand] >= 0.5F ? 0.0F : static_cast<float>(std::min({12, base.size[0] / 8, base.size[1] / 8, base.size[2] / 8}));
        if (!carry(state->scalars, scratch->spare, false) || !pass(Feed, feed, scratch->guess.view, scratch->spare)) {
            return false;
        }
        std::swap(state->scalars, scratch->spare);
    }
    return true;
}

bool VolumeSolver::refine(const ComputeRecording& to, const SimulationStep& step, std::size_t index, const Time& time, const VolumeState& coarse, VolumeState* state,
                          QString* error) {
    using namespace UpresValues;
    const std::vector<float>& v = step.volumes[index].solver;
    const std::int32_t finer = state->grid.size[0] / coarse.grid.size[0];
    std::uint64_t fed = 0;
    boxesOf(step, step.volumes[index], state->grid, time, &fed);
    if (!bricks_.grow(to, fed, state, error)) {
        return false;
    }
    Scratch* scratch = scratchOf(to, state->room, false, error);
    Scratch* means = scratch ? scratchOf(to, coarse.room, false, error) : nullptr; // `guess` of it: the means
    if (!means || !bricks_.begin(to, *state, error)) {
        return false;
    }
    DetailPush push{};
    push.origin[0] = state->grid.origin.x;
    push.origin[1] = state->grid.origin.y;
    push.origin[2] = state->grid.origin.z;
    push.origin[3] = state->grid.voxel;
    std::copy(state->grid.size, state->grid.size + 3, push.fine);
    push.fine[3] = finer;
    std::copy(coarse.grid.size, coarse.grid.size + 3, push.coarse);
    push.time = static_cast<float>(time.seconds);
    push.strength = std::max(v[Turbulence], 0.0F);
    push.roughness = v[Roughness];
    push.evolution = v[Evolution];
    push.keep = v[Keep];
    push.octaves = std::clamp(static_cast<std::int32_t>(std::lround(v[Octaves])), 1, 6);
    // The swirls are smaller than a coarse voxel: more than two of them a step is a blur.
    const int parts = finer >= 8 ? 2 : 1;
    push.dt = static_cast<float>(time.frame / parts);
    const auto pass = [&](Program program, const VolumeState& over, const GpuImage& guess, const GpuImage& out) {
        VkDescriptorSet set = VK_NULL_HANDLE;
        const std::vector<ComputeBinding> bindings{ComputeBinding::sampled(smooth_, state->table.view),    ComputeBinding::sampled(smooth_, state->scalars.view),
                                                   ComputeBinding::sampled(smooth_, guess.view),           ComputeBinding::sampled(smooth_, coarse.table.view),
                                                   ComputeBinding::sampled(smooth_, coarse.scalars.view),  ComputeBinding::sampled(smooth_, coarse.velocity.view),
                                                   ComputeBinding::stored(out.view),                       ComputeBinding::of(over.bricks),
                                                   ComputeBinding::of(bricks_.marks())};
        if (!programs_.prepare(program, error) || !programs_.bind(to, Detailing, bindings, &set, error)) {
            return false;
        }
        programs_.dispatchIndirect(to.command, program, set, &push, over.bricks.buffer, offsetof(VolumeBricks::Head, all));
        ComputePrograms::barrier(to.command);
        return true;
    };
    if (!pass(Want, coarse, state->scalars, scratch->spare) || !bricks_.update(to, *state, true, error)) {
        return false;
    }
    for (int part = 0; part < parts; ++part) {
        push.time = static_cast<float>(time.seconds + part * time.frame / parts);
        if (!pass(Drift, *state, state->scalars, scratch->guess) || !pass(Sharpen, *state, scratch->guess, scratch->spare)) {
            return false;
        }
        std::swap(state->scalars, scratch->spare);
    }
    constexpr int Rounds = 3;
    for (int round = 0; round < Rounds; ++round) {
        push.last = round + 1 == Rounds ? 1 : 0;
        if (!pass(Mean, coarse, state->scalars, means->guess) || !pass(Match, *state, means->guess, scratch->spare)) {
            return false;
        }
        std::swap(state->scalars, scratch->spare);
    }
    return true;
}

bool VolumeSolver::light(const ComputeRecording& to, const VolumeState& state, float absorption, const std::vector<Light>& lights, const GpuImage& out, int slices, float stride,
                         QString* error) {
    SimulationStep step; // the lights travel as sources
    for (const Light& light : lights) {
        SourceRecord record{};
        std::copy(light.begin(), light.end(), record.velocity);
        step.sources.push_back(record);
    }
    std::vector<ComputeBinding> tables;
    if (!tables_.upload(step, to.frame, &tables, error)) {
        return false;
    }
    Push push{};
    push.origin[3] = state.grid.voxel;
    std::copy(state.grid.size, state.grid.size + 3, push.size);
    push.sources = static_cast<std::int32_t>(lights.size());
    push.a[0] = absorption;
    push.a[2] = static_cast<float>(slices);
    push.a[3] = stride;
    const auto groups = [](std::int32_t cells) { return (static_cast<std::uint32_t>(cells) + LightGroup - 1) / LightGroup; };
    const VkImageView unused = state.table.view; // of numbers, as the shader declares it
    for (std::size_t first = 0; first < lights.size(); first += LightsASlab) {
        push.a[1] = static_cast<float>(first);
        if (!run(to, Lit, push, tables, state, {state.scalars.view, state.scalars.view, state.scalars.view, out.view, unused, unused},
                 {groups(out.width), groups(out.height), groups(slices)}, error)) {
            return false;
        }
    }
    return true;
}
