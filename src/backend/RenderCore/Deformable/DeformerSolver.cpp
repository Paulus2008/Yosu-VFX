#include "DeformerSolver.h"

#include "backend/RenderCore/Simulation/SimulationTables.h"

#include <QObject>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <map>

namespace {

using namespace DeformerSolverValues;

constexpr VkBufferUsageFlags Storage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
constexpr std::size_t Bindings = SimulationTables::Count + 10;
constexpr std::uint32_t Group = 128; // local_size_x
constexpr std::size_t KeptRows = 3;

float at(const std::vector<float>& values, int index) { return values[static_cast<std::size_t>(index)]; }
std::uint32_t groupsOf(std::size_t count, std::uint32_t group = Group) { return static_cast<std::uint32_t>((count + group - 1) / group); }

DeformerState::Rows keysOf(const std::vector<BodyRecord>& bodies) {
    DeformerState::Rows keys;
    keys.reserve(bodies.size());
    for (const BodyRecord& body : bodies) keys.push_back({body.key[0], body.key[1], body.key[2]});
    return keys;
}

} // namespace

struct DeformerSolver::Push { // Shaders/Simulation/deform.glsl
    float origin[4];
    std::int32_t range[4];
    float ended;
    float frame;
    float h;
    float time;
    std::int32_t first;
    std::int32_t count;
    std::uint32_t points;
    std::uint32_t rods;
    float gravity[4];
    float wind[4];
    float gust;
    std::uint32_t buckets;
    float unit;
    float mass;
};

DeformerSolver::DeformerSolver(SceneGpu& gpu)
    : gpu_(gpu), programs_(gpu,
                           {{std::vector<VkDescriptorType>(Bindings, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER), sizeof(Push)},
                            {{VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, VK_DESCRIPTOR_TYPE_STORAGE_BUFFER, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER, VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER},
                             sizeof(float) * 9}},
                           {{"deform.comp.load", 0}, {"deform.comp.predict", 0}, {"deform.comp.stretch", 0}, {"deform.comp.bend", 0}, {"deform.comp.chain", 0}, {"deform.comp.rod", 0},
                            {"deform.comp.turn", 0}, {"deform.comp.solid", 0}, {"deform.comp.tether", 0}, {"deform.comp.cells", 0}, {"deform.comp.press", 0},
                            {"deform.comp.contact", 0}, {"deform.comp.finish", 0}, {"deform.comp.settle", 0}, {"deform.comp.meet", 0}, {"deform.comp.air", 1}}) {
    static_assert(sizeof(Push) == 112, "Vulkan guarantees 128 bytes");
}
DeformerSolver::~DeformerSolver() {
    dropScratch(UINT64_MAX);
    if (smooth_) vkDestroySampler(gpu_.device(), smooth_, nullptr);
}

// --- room ------------------------------------------------------------------------------

bool DeformerSolver::allocate(DeformableModelHandle model, std::int32_t bodies, DeformerState* out, QString* error) {
    *out = {};
    out->bodies = bodies;
    const VkDeviceSize bytes = model->stateFloats() * sizeof(float);
    const bool ok = gpu_.createBuffer(bytes, Storage, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &out->state, error) &&
                    gpu_.createBuffer(static_cast<VkDeviceSize>(std::max(bodies, 1)) * DeformerState::BodyWords * 4, Storage, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &out->pushes, error);
    if (!ok) {
        gpu_.destroy(out->state);
        gpu_.destroy(out->pushes);
        *out = {};
        return false;
    }
    out->model = std::move(model);
    return true;
}

bool DeformerSolver::load(const ComputeRecording& to, const std::vector<float>& floats, const std::vector<BodyRecord>& bodies, double frameSeconds,
                          DeformerState* state, QString* error) {
    GpuBuffer staging;
    const VkDeviceSize bytes = floats.size() * sizeof(float);
    if (bytes != state->model->stateFloats() * sizeof(float)) {
        *error = QObject::tr("The baked deformables belong to another graph.");
        return false;
    }
    if (!gpu_.createBuffer(bytes + state->pushes.size, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, SceneGpu::HostMemory, &staging, error)) {
        return false;
    }
    auto* const host = static_cast<unsigned char*>(staging.mapped);
    std::memcpy(host, floats.data(), static_cast<std::size_t>(bytes));
    std::memset(host + bytes, 0, static_cast<std::size_t>(state->pushes.size));
    for (std::size_t b = 0; b < std::min(bodies.size(), static_cast<std::size_t>(state->bodies)); ++b) { // Known, Place of deform.glsl
        const BodyRecord& body = bodies[b];
        const auto a_second = static_cast<float>(1.0 / frameSeconds);
        struct {
            std::int32_t key[3];
            float centre[3];
            float turn[4];
            float speed[3];
            float spin[3];
        } known{};
        static_assert(sizeof(known) == 64);
        std::copy_n(body.key, 3, known.key);
        std::copy_n(body.centre, 3, known.centre);
        std::copy_n(body.turnNow, 4, known.turn);
        std::transform(body.travel, body.travel + 3, known.speed, [&](float way) { return way * a_second; });
        std::transform(body.spin, body.spin + 3, known.spin, [&](float way) { return way * a_second; });
        std::memcpy(host + bytes + (b * DeformerState::BodyWords + 45) * 4, &known, sizeof(known));
    }
    state->rows = keysOf(bodies);
    const VkBufferCopy all{0, 0, bytes};
    vkCmdCopyBuffer(to.command, staging.buffer, state->state.buffer, 1, &all);
    const VkBufferCopy felt{bytes, 0, state->pushes.size};
    vkCmdCopyBuffer(to.command, staging.buffer, state->pushes.buffer, 1, &felt);
    gpu_.retire(staging, to.frame);
    ComputePrograms::barrier(to.command);
    return true;
}

void DeformerSolver::retire(DeformerState& state, std::uint64_t frame) {
    gpu_.retire(state.state, frame);
    gpu_.retire(state.pushes, frame);
    state = {};
}
void DeformerSolver::dropScratch(std::uint64_t frame) {
    if (scratch_.frame <= frame) {
        gpu_.retire(scratch_.points, scratch_.frame);
        gpu_.retire(scratch_.cells, scratch_.frame);
        scratch_ = {};
    }
    for (auto row = rows_.begin(); row != rows_.end();) {
        if (row->frame <= frame) gpu_.retire(row->all, row->frame);
        row = row->frame <= frame ? rows_.erase(row) : std::next(row);
    }
}

const DeformerSolver::Rows* DeformerSolver::rowsOf(const ComputeRecording& to, const DeformableModel& model, QString* error) {
    const auto known = std::find_if(rows_.begin(), rows_.end(), [&](const Rows& rows) { return rows.key == model.key; });
    if (known != rows_.end()) {
        rows_.splice(rows_.begin(), rows_, known);
        rows_.front().frame = to.frame;
        return &rows_.front();
    }
    const std::pair<const void*, std::size_t> parts[4] = {{model.points.data(), model.points.size() * sizeof(DeformableModel::Point)},
                                                          {model.constraints.data(), model.constraints.size() * sizeof(DeformableModel::Constraint)},
                                                          {model.faces.data(), model.faces.size() * sizeof(std::int32_t)},
                                                          {model.rods.data(), model.rods.size() * sizeof(DeformableModel::Rod)}};
    const VkDeviceSize alignment = std::max<VkDeviceSize>(gpu_.context().limits().minStorageBufferOffsetAlignment, 16);
    Rows rows;
    rows.key = model.key;
    rows.frame = to.frame;
    VkDeviceSize bytes = 0;
    for (std::size_t i = 0; i < 4; ++i) {
        rows.at[i] = bytes;
        rows.sizes[i] = std::max<VkDeviceSize>(parts[i].second, 16); // a binding is never empty
        bytes += (rows.sizes[i] + alignment - 1) / alignment * alignment;
    }
    GpuBuffer staging;
    if (!gpu_.createBuffer(bytes, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, SceneGpu::HostMemory, &staging, error)) {
        return nullptr;
    }
    if (!gpu_.createBuffer(bytes, Storage, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &rows.all, error)) {
        gpu_.destroy(staging);
        return nullptr;
    }
    std::memset(staging.mapped, 0, static_cast<std::size_t>(bytes));
    for (std::size_t i = 0; i < 4; ++i) {
        if (parts[i].second > 0) std::memcpy(static_cast<unsigned char*>(staging.mapped) + rows.at[i], parts[i].first, parts[i].second);
    }
    const VkBufferCopy all{0, 0, bytes};
    vkCmdCopyBuffer(to.command, staging.buffer, rows.all.buffer, 1, &all);
    gpu_.retire(staging, to.frame);
    ComputePrograms::barrier(to.command);
    rows_.push_front(rows);
    while (rows_.size() > KeptRows) {
        gpu_.retire(rows_.back().all, rows_.back().frame);
        rows_.pop_back();
    }
    return &rows_.front();
}

// --- steps -----------------------------------------------------------------------------

bool DeformerSolver::blow(const ComputeRecording& to, const SimulationStep& step, const std::vector<VolumeState>& volumes, const DeformerState& state, QString* error) {
    const float push = at(step.deformer.solver, Flow);
    for (const std::int32_t wind : step.deformer.winds) {
        const VolumeState* volume = wind >= 0 && static_cast<std::size_t>(wind) < volumes.size() ? &volumes[static_cast<std::size_t>(wind)] : nullptr;
        if (!volume || volume->isEmpty() || !volume->velocity || push <= 0.0F) {
            continue;
        }
        if (!smooth_) {
            VkSamplerCreateInfo sampler{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
            sampler.magFilter = sampler.minFilter = VK_FILTER_LINEAR;
            sampler.addressModeU = sampler.addressModeV = sampler.addressModeW = VK_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
            if (!SceneGpu::check(vkCreateSampler(gpu_.device(), &sampler, nullptr, &smooth_), "vkCreateSampler", error)) {
                return false;
            }
        }
        const SimulationGrid& grid = volume->grid;
        const auto points = static_cast<std::int32_t>(state.model->points.size());
        struct {
            float origin[4];
            std::int32_t size[4];
            float push;
        } const pass{{grid.origin.x, grid.origin.y, grid.origin.z, grid.voxel}, {grid.size[0], grid.size[1], grid.size[2], points}, push};
        VkDescriptorSet set = VK_NULL_HANDLE;
        if (!programs_.prepare(Air, error) ||
            !programs_.bind(to, 1, {ComputeBinding::of(state.state), ComputeBinding::of(scratch_.points), ComputeBinding::sampled(smooth_, volume->table.view),
                                    ComputeBinding::sampled(smooth_, volume->velocity.view)}, &set, error)) {
            return false;
        }
        programs_.dispatch(to.command, Air, set, &pass, groupsOf(state.model->points.size()));
        ComputePrograms::barrier(to.command);
    }
    return true;
}

bool DeformerSolver::follow(const ComputeRecording& to, const std::vector<BodyRecord>& bodies, DeformerState* state, QString* error) {
    DeformerState::Rows rows = keysOf(bodies);
    if (rows == state->rows) {
        return true;
    }
    const auto count = static_cast<std::int32_t>(rows.size());
    const std::int32_t room = count > state->bodies ? count * 2 : state->bodies;
    constexpr VkDeviceSize Each = DeformerState::BodyWords * 4;
    GpuBuffer moved;
    if (!gpu_.createBuffer(static_cast<VkDeviceSize>(std::max(room, 1)) * Each, Storage, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &moved, error)) {
        return false;
    }
    std::map<DeformerState::Rows::value_type, std::size_t> before;
    for (std::size_t row = 0; row < state->rows.size(); ++row) before.emplace(state->rows[row], row);
    std::vector<VkBufferCopy> copies;
    for (std::size_t row = 0; row < rows.size(); ++row) {
        const auto was = before.find(rows[row]);
        if (was == before.end()) {
            continue;
        }
        VkBufferCopy* last = copies.empty() ? nullptr : &copies.back();
        if (last && last->srcOffset + last->size == was->second * Each && last->dstOffset + last->size == row * Each) {
            last->size += Each;
        } else {
            copies.push_back({was->second * Each, row * Each, Each});
        }
    }
    vkCmdFillBuffer(to.command, moved.buffer, 0, VK_WHOLE_SIZE, 0);
    ComputePrograms::barrier(to.command);
    if (!copies.empty()) {
        vkCmdCopyBuffer(to.command, state->pushes.buffer, moved.buffer, static_cast<std::uint32_t>(copies.size()), copies.data());
        ComputePrograms::barrier(to.command);
    }
    gpu_.retire(state->pushes, to.frame);
    state->pushes = moved;
    state->bodies = room;
    state->rows = std::move(rows);
    return true;
}

bool DeformerSolver::advance(const ComputeRecording& to, const SimulationStep& step, const std::vector<ComputeBinding>& tables, const std::vector<VolumeState>& volumes,
                             const Moment& now, DeformerState* state, QString* error) {
    const DeformableModel& model = *state->model;
    const SimulationStep::Deformer& deformer = step.deformer;
    if (deformer.solver.empty() || !deformer.model || deformer.model->key != model.key) {
        *error = QObject::tr("The simulation changed while it ran.");
        return false;
    }
    for (std::size_t p = 0; p < Air; ++p) {
        if (!programs_.prepare(p, error)) {
            return false;
        }
    }
    const std::size_t points = model.points.size();
    const std::size_t rods = model.rods.size();
    std::uint32_t buckets = 1024;
    while (buckets < 2 * points) buckets *= 2;
    const auto ensure = [&](GpuBuffer& buffer, VkDeviceSize bytes) {
        if (buffer.size >= bytes) {
            return true;
        }
        gpu_.retire(buffer, scratch_.frame);
        return gpu_.createBuffer(bytes, Storage, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &buffer, error);
    };
    const Rows* rows = rowsOf(to, model, error);
    if (!rows || !ensure(scratch_.points, (4 * points + 2 * rods) * 16) || !ensure(scratch_.cells, (buckets + points) * 4)) {
        return false;
    }
    scratch_.frame = to.frame;
    const auto bodies = static_cast<std::int32_t>(deformer.bodies.size());
    if (!follow(to, deformer.bodies, state, error)) {
        return false;
    }
    GpuBuffer pins;
    GpuBuffer bodyRows;
    const auto put = [&](const auto& rows, GpuBuffer* buffer) {
        const std::size_t each = sizeof(rows[0]);
        if (!gpu_.createBuffer(std::max<std::size_t>(rows.size(), 1) * each, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, SceneGpu::HostMemory, buffer, error)) {
            return false;
        }
        if (!rows.empty()) std::memcpy(buffer->mapped, rows.data(), rows.size() * each);
        return true;
    };
    if (!put(deformer.pins, &pins) || !put(deformer.bodies, &bodyRows)) {
        gpu_.destroy(pins);
        return false;
    }
    std::vector<ComputeBinding> bindings = tables;
    for (const GpuBuffer* buffer : {&state->state, &scratch_.points, &scratch_.cells}) bindings.push_back(ComputeBinding::of(*buffer));
    for (std::size_t i = 0; i < 4; ++i) bindings.push_back(ComputeBinding::of(rows->all.buffer, rows->at[i], rows->sizes[i]));
    bindings.push_back(ComputeBinding::of(pins));
    bindings.push_back(ComputeBinding::of(state->pushes));
    bindings.push_back(ComputeBinding::of(bodyRows));
    gpu_.retire(pins, to.frame);
    gpu_.retire(bodyRows, to.frame);
    vkCmdFillBuffer(to.command, scratch_.points.buffer, 0, VK_WHOLE_SIZE, 0);
    ComputePrograms::barrier(to.command);
    VkDescriptorSet set = VK_NULL_HANDLE;
    if (!blow(to, step, volumes, *state, error) || !programs_.bind(to, 0, bindings, &set, error)) {
        return false;
    }

    const std::vector<float>& v = deformer.solver;
    const int parts = std::clamp(static_cast<int>(std::lround(at(v, Substeps))), 1, 400);
    const bool collide = at(v, Collide) > 0.5F && model.reach > 0.0F;
    const bool touches = collide || deformer.colliders > 0 || std::any_of(deformer.pins.begin(), deformer.pins.end(), [](const PinRecord& pin) { return pin.kind[0] == PinRecord::Body; });
    const bool tethers = std::any_of(model.points.begin(), model.points.end(), [](const DeformableModel::Point& p) { return p.anchor >= 0; });
    Push push{};
    push.range[0] = deformer.wind;
    push.range[1] = bodies;
    push.range[2] = deformer.firstCollider;
    push.range[3] = deformer.colliders;
    push.frame = static_cast<float>(now.frameSeconds);
    push.h = static_cast<float>(now.frameSeconds / parts);
    push.points = static_cast<std::uint32_t>(points);
    push.rods = static_cast<std::uint32_t>(rods);
    std::copy_n(v.data() + Gravity, 3, push.gravity);
    push.gravity[3] = collide ? model.reach : 0.0F;
    std::copy_n(v.data() + Wind, 3, push.wind);
    push.wind[3] = std::max(at(v, Gusts), 0.0F);
    push.gust = std::max(at(v, GustSize), 1e-3F);
    push.buckets = buckets;
    push.unit = 1.0e7F / std::max(model.mass, 1e-9F); // of a part of a frame: 100 m / s of all of it at once
    push.mass = model.mass;
    const auto over = [&](Program program, std::uint32_t groups) {
        programs_.dispatch(to.command, program, set, &push, groups);
        ComputePrograms::barrier(to.command);
    };
    static constexpr Program Solving[DeformableModel::Kinds] = {Stretch, Bend, Chain, Rod, Turn, Solid};
    push.ended = 0.0F;
    if (bodies > 0) over(Meet, groupsOf(static_cast<std::size_t>(bodies), 16));
    for (int part = 0; part < parts; ++part) {
        push.ended = static_cast<float>(part + 1) / static_cast<float>(parts);
        push.time = static_cast<float>(now.seconds + now.frameSeconds * part / parts);
        push.first = part;
        over(Load, groupsOf(points));
        over(Predict, groupsOf(std::max(points, rods)));
        for (const DeformableModel::Batch& batch : model.batches) {
            push.first = batch.first;
            push.count = batch.count;
            over(Solving[static_cast<std::size_t>(batch.kind)], groupsOf(static_cast<std::size_t>(batch.count)));
        }
        push.first = part;
        if (tethers) over(Tether, groupsOf(points));
        if (collide) {
            vkCmdFillBuffer(to.command, scratch_.cells.buffer, 0, static_cast<VkDeviceSize>(buckets) * 4, 0);
            ComputePrograms::barrier(to.command);
            over(Cells, groupsOf(points));
            over(Press, groupsOf(points));
        }
        if (touches) over(Contact, groupsOf(points));
        over(Finish, groupsOf(std::max(points, rods)));
        if (bodies > 0) over(Settle, groupsOf(static_cast<std::size_t>(bodies), 16));
    }
    return true;
}
