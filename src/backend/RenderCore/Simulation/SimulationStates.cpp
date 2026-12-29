#include "SimulationStates.h"

#include "backend/Concurrency/Parallel.h"
#include "backend/RenderCore/Device/DriverGuard.h"
#include "backend/Scene3D/Model/Hash64.h"

#include <QLoggingCategory>
#include <QObject>

#include <algorithm>
#include <cstring>
#include <optional>

namespace {

Q_LOGGING_CATEGORY(lcStates, "fx.simulation.states", QtWarningMsg)

constexpr int B = VolumeFrame::Brick;
constexpr std::size_t MostChunks = 128; // of a state: a driver has only so many pieces of memory
constexpr int MostCuts = 4; // of a state into smaller pieces

// The blocks of a frame in memory, for a GPU they do not fit on.
class HeldPages final : public ParticlePages {
public:
    explicit HeldPages(std::vector<ParticleBlock> blocks) : blocks_(std::move(blocks)) {}
    ParticleBlock read(std::size_t block, QString*) const override { return blocks_[block]; }

private:
    std::vector<ParticleBlock> blocks_;
};

// All of an image.
VkBufferImageCopy wholeOf(const GpuImage& image, VkDeviceSize offset) {
    VkBufferImageCopy copy{};
    copy.bufferOffset = offset;
    copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copy.imageExtent = {static_cast<std::uint32_t>(image.width), static_cast<std::uint32_t>(image.height), static_cast<std::uint32_t>(image.depth)};
    return copy;
}
VkDeviceSize sizeOf(const GpuImage& image, VkDeviceSize texel) {
    return static_cast<VkDeviceSize>(image.width) * static_cast<VkDeviceSize>(image.height) * static_cast<VkDeviceSize>(image.depth) * texel;
}

std::uint64_t contentOf(std::uint64_t key, std::int32_t step) {
    Hasher64 hasher(key);
    hasher.add(step);
    return hasher.value();
}

} // namespace

SimulationStates::~SimulationStates() { clear(0); }

void SimulationStates::drop(Run& run, std::uint64_t frame) {
    solver_.retire(run.now, frame);
    for (Mark& mark : run.marks) {
        keep(mark);
    }
    run.marks.clear();
}
void SimulationStates::keep(std::shared_ptr<const FrameBufferBlock> data, std::uint64_t frame) {
    if (data) {
        kept_.emplace_back(frame, std::move(data));
    }
}
void SimulationStates::keep(Mark& mark) {
    for (Mark::Chunk& chunk : mark.chunks) {
        keep(std::move(chunk.filling), mark.frame);
    }
}
void SimulationStates::settle(std::uint64_t finished) {
    finished_ = finished;
    kept_.erase(std::remove_if(kept_.begin(), kept_.end(), [finished](const auto& entry) { return entry.first <= finished; }), kept_.end());
    for (Run& run : runs_) {
        for (Mark& mark : run.marks) {
            if (mark.frame > finished) {
                continue;
            }
            for (Mark::Chunk& chunk : mark.chunks) {
                QString error;
                if (chunk.filling && pool_->invalidate(chunk.filling.get(), &error)) {
                    chunk.block = memory_->put(std::move(chunk.filling), chunk.bytes, pool_);
                }
                chunk.filling.reset();
            }
        }
        const auto broken = [](const Mark& mark) { return std::any_of(mark.chunks.begin(), mark.chunks.end(), [](const Mark::Chunk& c) { return !c.filling && !c.block; }); };
        run.marks.erase(std::remove_if(run.marks.begin(), run.marks.end(), broken), run.marks.end());
    }
}
void SimulationStates::clear(std::uint64_t frame) {
    for (Run& run : runs_) {
        drop(run, std::max(frame, frame_));
    }
    runs_.clear();
}
void SimulationStates::recover(std::uint64_t frame) {
    for (auto run = runs_.begin(); run != runs_.end();) {
        const bool wrong = run->now.step >= 0 && isShort(run->now); // and so are its marks
        std::vector<Mark> arrived;
        for (Mark& mark : run->marks) {
            const bool whole = !wrong && std::all_of(mark.chunks.begin(), mark.chunks.end(), [](const Mark::Chunk& chunk) { return !chunk.filling && chunk.block; });
            if (whole) {
                arrived.push_back(std::move(mark));
            } else {
                keep(mark);
            }
        }
        run->marks = std::move(arrived);
        leave(*run, std::max(frame, frame_));
        run = run->marks.empty() ? runs_.erase(run) : std::next(run);
    }
}
std::shared_ptr<SimulationStates::Saved> SimulationStates::save() {
    recover(frame_);
    auto saved = std::make_shared<Saved>();
    saved->runs = std::move(runs_);
    saved->pool = pool_;
    runs_.clear();
    return saved;
}
void SimulationStates::adopt(std::shared_ptr<Saved> saved) {
    if (!saved || saved->runs.empty()) {
        return;
    }
    memory_ = memory_ ? memory_ : MemoryTierManager::shared();
    pool_ = pool_ ? pool_ : saved->pool;
    for (Run& run : saved->runs) {
        run.used = call_;
        for (Mark& mark : run.marks) {
            mark.frame = 0; // no recording of here writes them
        }
    }
    runs_.splice(runs_.end(), saved->runs);
}
std::uint64_t SimulationStates::bytes() const {
    std::uint64_t sum = 0;
    for (const Run& run : runs_) {
        sum += run.now.bytes();
    }
    return sum;
}
std::uint64_t SimulationStates::savedBytes() const {
    std::uint64_t sum = 0;
    for (const Run& run : runs_) {
        for (const Mark& mark : run.marks) {
            sum += mark.bytes;
        }
    }
    return sum;
}
SimulationStates::Run* SimulationStates::find(std::uint64_t key) {
    const auto found = std::find_if(runs_.begin(), runs_.end(), [key](const Run& run) { return run.key == key; });
    return found == runs_.end() ? nullptr : &*found;
}

void SimulationStates::leave(Run& run, std::uint64_t frame) {
    solver_.retire(run.now, frame);
    run.now = {};
    run.now.step = -1;
}
void SimulationStates::letGo() {
    for (Run& run : runs_) {
        run.used = std::min(run.used, call_ - 1);
    }
}

bool SimulationStates::release(std::uint64_t frame) {
    bool any = false;
    for (auto run = runs_.begin(); run != runs_.end();) {
        if (run->used == call_ || run->now.bytes() == 0) {
            ++run;
            continue;
        }
        any = true;
        if (run->baked) {
            drop(*run, frame);
            run = runs_.erase(run);
        } else {
            crowded_ = run->used + Late < call_ ? crowded_ : call_;
            leave(*run++, frame);
        }
    }
    return any;
}

// Where a run is goes outside while there are more than fit; it goes on from its last mark. The
// longest unused go altogether while there are too many.
void SimulationStates::trim(std::uint64_t frame, std::uint64_t available) {
    const auto isLate = [this](const Run& run) { return run.used + Late < call_; };
    const auto count = [this](const auto& which) { return static_cast<std::size_t>(std::count_if(runs_.begin(), runs_.end(), which)); };
    for (;;) {
        const std::uint64_t held = bytes();
        const bool tight = available < held / 2;
        const bool many = available / 4 < held && count([](const Run& r) { return !r.baked && r.now.bytes() > 0; }) > KeptRuns;
        const bool frames = count([](const Run& r) { return r.baked; }) > KeptFrames;
        const bool surplus = count([&](const Run& r) { return !r.baked && isLate(r); }) > KeptRuns;
        const auto goes = [&](const Run& run) { return run.baked ? frames || tight : surplus && isLate(run); };
        auto oldest = runs_.end();
        for (auto it = runs_.begin(); it != runs_.end(); ++it) {
            const bool may = it->used != call_ && (goes(*it) || ((tight || (many && !it->baked)) && it->now.bytes() > 0));
            oldest = may && (oldest == runs_.end() || it->used < oldest->used) ? it : oldest;
        }
        if (oldest == runs_.end()) {
            return;
        }
        if (goes(*oldest)) {
            drop(*oldest, frame);
            runs_.erase(oldest);
        } else {
            crowded_ = isLate(*oldest) ? crowded_ : call_;
            leave(*oldest, frame);
        }
        if (tight) {
            return; // what goes is free only once the GPU is done with it
        }
    }
}

// Marks may take a quarter of what the caches have: then every other one goes, and the
// gaps between those that stay are twice as long.
void SimulationStates::thin(Run& run) {
    if (savedBytes() <= memory_->capacity() / 4 || run.marks.size() < 2) {
        return;
    }
    std::vector<Mark> kept;
    for (std::size_t i = 0; i < run.marks.size(); ++i) {
        if (i % 2 == 1) {
            kept.push_back(std::move(run.marks[i]));
        } else {
            keep(run.marks[i]);
        }
    }
    run.marks = std::move(kept);
}

namespace {

// Everything a state is, in a fixed order, each with its places in the chunks: buffers
// are cut anywhere, images between their layers.
struct Parts {
    struct OfBuffer {
        const GpuBuffer* part = nullptr;
        VkDeviceSize from = 0;
        VkDeviceSize size = 0;
        std::size_t chunk = 0;
        VkDeviceSize at = 0;
    };
    struct OfImage {
        const GpuImage* part = nullptr;
        VkBufferImageCopy region{};
        std::size_t chunk = 0;
    };

    Parts(const SimulationState& state, VkDeviceSize chunk) : most(chunk) {
        const auto buffer = [this](const GpuBuffer& part) {
            for (VkDeviceSize from = 0; part.buffer && from < part.size;) {
                const VkDeviceSize size = std::min(part.size - from, room(16));
                buffers.push_back({&part, from, size, chunks.size() - 1, take(size)});
                from += size;
            }
        };
        const auto image = [this](const GpuImage& part, VkDeviceSize texel) {
            const VkDeviceSize layer = static_cast<VkDeviceSize>(part.width) * static_cast<VkDeviceSize>(part.height) * texel;
            for (int from = 0; part && from < part.depth;) {
                const int layers = static_cast<int>(std::min<VkDeviceSize>(static_cast<VkDeviceSize>(part.depth - from), std::max<VkDeviceSize>(room(layer) / layer, 1)));
                VkBufferImageCopy region = wholeOf(part, take(layer * static_cast<VkDeviceSize>(layers)));
                region.imageOffset.z = from;
                region.imageExtent.depth = static_cast<std::uint32_t>(layers);
                images.push_back({&part, region, chunks.size() - 1});
                from += layers;
            }
        };
        const LiquidState& liquid = state.liquid;
        for (const GpuBuffer* part : {&state.particles, &state.counts, &liquid.particles, &liquid.head, &liquid.flow, &liquid.level, &state.grains.grains, &state.grains.head,
                                      &state.grains.pushes, &state.deformer.state, &state.deformer.pushes}) {
            buffer(*part);
        }
        for (const VolumeState& volume : state.volumes) {
            buffer(volume.bricks);
            image(volume.table, 4);
            image(volume.scalars, 8);
            image(volume.velocity, 8);
            image(volume.pressure, 4);
        }
    }
    std::vector<OfBuffer> buffers;
    std::vector<OfImage> images;
    const VkDeviceSize most;          // for a chunk, but for a layer that is larger
    std::vector<VkDeviceSize> chunks; // their sizes
    VkDeviceSize bytes = 0;

private:
    // Left in the last chunk; a new one if `least` does not fit there.
    VkDeviceSize room(VkDeviceSize least) {
        if (chunks.empty() || (chunks.back() > 0 && chunks.back() + least > most)) {
            chunks.push_back(0);
        }
        return most - std::min(chunks.back(), most);
    }
    VkDeviceSize take(VkDeviceSize size) {
        const VkDeviceSize at = chunks.back();
        const VkDeviceSize whole = (size + 15) / 16 * 16;
        chunks.back() += whole;
        bytes += whole;
        return at;
    }
};

} // namespace

bool SimulationStates::save(const SimulationSolver::Recording& to, const SimulationState& state, Mark* out) {
    if (!memory_) {
        memory_ = MemoryTierManager::shared();
        pool_ = std::make_shared<VulkanHostFramePool>(gpu_.sharedContext());
    }
    if (state.pages) {
        return false; // too large to keep twice
    }
    pool_->setBudget(memory_->hostBudget());
    std::vector<Mark::Chunk> chunks;
    std::vector<VkBuffer> targets;
    std::uint64_t most = 0;
    // Without memory for its pieces: smaller ones, once older states have moved to the drive.
    const auto cut = [&](const Parts& parts) {
        chunks.clear();
        targets.clear();
        for (const VkDeviceSize size : parts.chunks) {
            chunks.push_back({static_cast<std::size_t>(size), pool_->allocate(static_cast<std::size_t>(size)), {}});
            targets.push_back(chunks.back().filling ? pool_->bufferFor(chunks.back().filling.get()) : VK_NULL_HANDLE);
            if (!targets.back()) {
                return false;
            }
        }
        return true;
    };
    std::optional<Parts> made;
    for (int tries = 0;; ++tries) {
        most = chunk_ > 0 ? chunk_ : memory_->chunkBytes();
        made.emplace(state, most);
        if (made->chunks.size() > MostChunks) {
            most = (made->bytes / MostChunks / 16 + 1) * 16;
            made.emplace(state, most);
        }
        if (!memory_->fits(made->bytes) && !memory_->canSpill()) {
            return false; // no room for one is no failure
        }
        if (cut(*made)) {
            break;
        }
        chunks.clear();
        memory_->noteShortage();
        if (tries == MostCuts || made->bytes > memory_->hostBudget() || !memory_->waitForRoom(made->bytes)) {
            return false;
        }
    }
    const Parts& parts = *made;
    SimulationSolver::barrier(to.command);
    for (const Parts::OfBuffer& each : parts.buffers) {
        const VkBufferCopy region{each.from, each.at, each.size};
        vkCmdCopyBuffer(to.command, each.part->buffer, targets[each.chunk], 1, &region);
    }
    for (const Parts::OfImage& each : parts.images) {
        vkCmdCopyImageToBuffer(to.command, each.part->image, VK_IMAGE_LAYOUT_GENERAL, targets[each.chunk], 1, &each.region);
    }
    VkMemoryBarrier toHost{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    toHost.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    toHost.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    vkCmdPipelineBarrier(to.command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &toHost, 0, nullptr, 0, nullptr);
    SimulationSolver::barrier(to.command);
    out->step = state.step;
    out->systems = state.systems;
    for (const VolumeState& volume : state.volumes) {
        out->volumes.push_back({volume.grid, volume.room, static_cast<bool>(volume.velocity), volume.file});
    }
    out->liquid = state.liquid.grid;
    out->liquidRoom = state.liquid.room;
    out->grains = state.grains.grid;
    out->grainRoom = state.grains.room;
    out->grainBodies = state.grains.bodies;
    out->deformer = state.deformer.model;
    out->deformerBodies = state.deformer.bodies;
    out->deformerRows = state.deformer.rows;
    out->bytes = parts.bytes;
    out->chunks = std::move(chunks);
    out->most = most;
    out->frame = to.frame;
    return true;
}

bool SimulationStates::restore(const SimulationSolver::Recording& to, Run& run, std::int32_t step, QString* error) {
    std::vector<std::shared_ptr<const FrameBufferBlock>> data;
    const Mark* mark = nullptr;
    while (!mark) {
        auto best = run.marks.end();
        for (auto it = run.marks.begin(); it != run.marks.end(); ++it) {
            best = it->step <= step && (best == run.marks.end() || it->step > best->step) ? it : best;
        }
        if (best == run.marks.end()) {
            return false;
        }
        for (const Mark::Chunk& chunk : best->chunks) { // several at a time from the drive
            chunk.block.prefetch();
        }
        data.clear();
        for (const Mark::Chunk& chunk : best->chunks) {
            data.push_back(chunk.filling ? std::shared_ptr<const FrameBufferBlock>(chunk.filling) : chunk.block.acquire());
        }
        if (std::find(data.begin(), data.end(), nullptr) == data.end()) {
            mark = &*best;
        } else {
            keep(*best);
            run.marks.erase(best); // the drive lost some of it
        }
    }
    SimulationState made;
    made.step = mark->step;
    made.systems = mark->systems;
    made.liquid.grid = mark->liquid;
    made.liquid.room = mark->liquidRoom;
    made.grains.grid = mark->grains;
    made.grains.room = mark->grainRoom;
    made.grains.bodies = mark->grainBodies;
    made.deformer.model = mark->deformer;
    made.deformer.bodies = mark->deformerBodies;
    if (!solver_.allocate(to, &made, error)) {
        return false;
    }
    made.deformer.rows = mark->deformerRows;
    for (const Mark::Volume& kept : mark->volumes) {
        VolumeState& volume = made.volumes.emplace_back();
        volume.grid = kept.grid;
        volume.room = kept.room;
        volume.spare = run.spare;
        volume.file = kept.file;
        if (!volume.isEmpty() && !solver_.volumes().bricks().allocate(to, kept.flows, &volume, error)) {
            solver_.retire(made, to.frame);
            return false;
        }
    }
    const Parts parts(made, mark->most); // cut as it was then
    std::vector<VkBuffer> sources;
    for (std::size_t i = 0; i < parts.chunks.size(); ++i) {
        VkBuffer source = pool_->bufferFor(data[i].get());
        if (source) {
            if (!pool_->flush(data[i].get(), error)) {
                solver_.retire(made, to.frame);
                return false;
            }
            keep(data[i], to.frame); // the GPU reads it where it lies
        } else {
            GpuBuffer staging;
            if (!gpu_.createBuffer(parts.chunks[i], VK_BUFFER_USAGE_TRANSFER_SRC_BIT, SceneGpu::HostMemory, &staging, error)) {
                solver_.retire(made, to.frame);
                return false;
            }
            std::memcpy(staging.mapped, data[i]->data, static_cast<std::size_t>(parts.chunks[i]));
            data[i].reset();
            source = staging.buffer;
            gpu_.retire(staging, to.frame);
        }
        sources.push_back(source);
    }
    SimulationSolver::barrier(to.command);
    for (const Parts::OfBuffer& each : parts.buffers) {
        const VkBufferCopy region{each.at, each.from, each.size};
        vkCmdCopyBuffer(to.command, sources[each.chunk], each.part->buffer, 1, &region);
    }
    for (const Parts::OfImage& each : parts.images) {
        vkCmdCopyBufferToImage(to.command, sources[each.chunk], each.part->image, VK_IMAGE_LAYOUT_GENERAL, 1, &each.region);
    }
    SimulationSolver::barrier(to.command);
    if (!made.liquid.isEmpty()) {
        made.liquid.spare = run.spare;
        solver_.liquid().report(to, made.step, &made.liquid);
    }
    if (!made.grains.isEmpty()) {
        made.grains.spare = run.spare;
        solver_.grains().report(to, made.step, &made.grains);
    }
    for (VolumeState& volume : made.volumes) {
        if (!volume.isEmpty()) {
            solver_.volumes().bricks().report(to, made.step, &volume);
        }
    }
    solver_.retire(run.now, to.frame);
    run.now = std::move(made);
    return true;
}

const SimulationState* SimulationStates::prepare(const SimulationRecipe& recipe, SimulationSource& source, const PicturesOf& pictures, bool bakes,
                                                 const Submit& submit, QString* error) {
    const std::uint64_t held = bytes();
    const std::uint64_t before = steps_;
    const SimulationState* state = prepareOnce(recipe, source, pictures, bakes, submit, error);
    if (!state && !error->isEmpty() && held > 0) {
        // The failure has let go of all states: with their memory it may work.
        gpu_.context().waitIdle();
        error->clear();
        state = prepareOnce(recipe, source, pictures, bakes, submit, error);
    }
    qCDebug(lcStates, "simulation %016llx: step %d, %llu simulated for it; %zu kept, %.0f MB on the GPU, %.0f MB outside", static_cast<unsigned long long>(recipe.stateKey()),
            std::min(recipe.step, recipe.last), static_cast<unsigned long long>(steps_ - before), runs_.size(), static_cast<double>(bytes()) / 1e6, static_cast<double>(savedBytes()) / 1e6);
    return state;
}

bool SimulationStates::isShort(const SimulationRecipe& recipe) {
    const Run* run = find(recipe.stateKey());
    return run && run->now.step >= 0 && isShort(run->now);
}
std::int32_t SimulationStates::reach(const SimulationRecipe& recipe, SimulationSource& source, std::int32_t most) {
    const std::int32_t wanted = std::min(recipe.step, recipe.last);
    if (find(contentOf(recipe.bake ^ 0xBA4EDULL, wanted)) || source.baked(recipe)) {
        return wanted;
    }
    std::int32_t from = 0;
    if (const Run* run = find(recipe.stateKey()); run && !(run->now.step >= 0 && isShort(run->now))) {
        from = run->now.step <= wanted ? std::max(run->now.step, 0) : 0;
        for (const Mark& mark : run->marks) {
            from = mark.step <= wanted ? std::max(from, mark.step) : from;
        }
    }
    return std::min(from + most, wanted);
}

const SimulationState* SimulationStates::prepareOnce(const SimulationRecipe& recipe, SimulationSource& source, const PicturesOf& pictures, bool bakes,
                                                     const Submit& submit, QString* error) {
    if (recipe.step < 0 || !recipe.timeline || !solver_.initialize(error)) {
        return nullptr;
    }
    if (!bakes) {
        return simulated(recipe, source, pictures, submit, error);
    }
    const std::uint64_t key = contentOf(recipe.bake ^ 0xBA4EDULL, std::min(recipe.step, recipe.last));
    if (Run* known = find(key)) {
        known->used = call_;
        return &known->now;
    }
    const std::shared_ptr<const SimulationFrame> frame = source.baked(recipe);
    if (!frame) {
        return simulated(recipe, source, pictures, submit, error);
    }
    Run run;
    run.key = key;
    run.used = call_;
    run.baked = true;
    const DeformableModelHandle model = frame->deformer.empty() ? nullptr : source.step(recipe, 0).deformer.model;
    const bool ok = submit([&](const SimulationSolver::Recording& to, QString* why) {
        frame_ = to.frame;
        return upload(to, *frame, model, &run.now, why);
    }, false, error);
    if (!ok) {
        drop(run, frame_);
        return nullptr;
    }
    run.now.content = key;
    ++loads_;
    runs_.push_back(std::move(run));
    return &runs_.back().now;
}

const SimulationState* SimulationStates::simulated(const SimulationRecipe& recipe, SimulationSource& source, const PicturesOf& pictures,
                                                   const Submit& submit, QString* error) {
    const std::uint64_t key = recipe.stateKey();
    Run* run = find(key);
    if (!run) {
        runs_.emplace_back();
        run = &runs_.back();
        run->key = key;
        run->now.step = -1;
    }
    run->used = call_;
    BodyExchange* const exchange = source.exchange(recipe);
    const auto startOver = [&] {
        // Its memory goes with the next recording (arrive): a picture may still read it, and
        // that was recorded after the last step.
        for (Mark& old : run->marks) {
            keep(old);
        }
        run->marks.clear();
        run->now.step = -1;
        if (exchange && run->pushes) {
            exchange->forget(recipe);
        }
        run->pushes = false;
    };
    if (run->now.step >= 0 && isShort(run->now)) { // all of it is wrong since then
        startOver();
        run->spare *= 2.0F;
    }
    const std::int32_t wanted = std::min(recipe.step, recipe.last);
    std::int32_t mark = -1;
    for (const Mark& candidate : run->marks) {
        mark = candidate.step <= wanted ? std::max(mark, candidate.step) : mark;
    }
    const bool behind = run->now.step >= 0 && run->now.step <= wanted; // go on from here
    const auto arrive = [&] { // at the last mark, or at the start
        return submit([&](const SimulationSolver::Recording& to, QString* why) {
            frame_ = to.frame;
            if (restore(to, *run, wanted, why)) {
                return true;
            }
            if (!why->isEmpty()) {
                return false;
            }
            solver_.retire(run->now, to.frame);
            run->now = {};
            const SimulationStep first = source.step(recipe, 0);
            SimulationSolver::Grids grids = source.grids(recipe);
            SimulationRecipe larger = recipe; // cells
            while (recipe.mayCoarsen && run->coarser < 8 && !grids.liquid.isEmpty() &&
                   LiquidSolver::bytesOf(grids.liquid, LiquidSolver::roomOf(first.liquid, grids.liquid, run->spare)) > gpu_.roomForFields() / 10 * 9) {
                run->coarser *= 2;
                larger.voxelShare = recipe.voxelShare * run->coarser;
                grids = source.grids(larger);
            }
            grids.spare *= run->spare;
            return solver_.begin(to, recipe, first, grids, &run->now, why);
        }, !recipe.mayCoarsen, error); // of files: what they were copied from goes at once
    };
    if ((!behind || mark > run->now.step) && !arrive()) {
        return nullptr; // `run` is gone
    }
    // Volumes a few steps at a time: the GPU also has a picture to show. What is final waits for
    // each: only then it is known how much room the next one needs.
    const bool waits = !recipe.mayCoarsen && !run->now.volumes.empty();
    const auto bricks = [&] {
        std::int64_t sum = 0;
        for (const VolumeState& volume : run->now.volumes) {
            sum += volume.room;
        }
        return sum;
    };
    std::int64_t particles = 0;
    for (const ParticleSystem& system : run->now.systems) {
        particles += system.capacity;
    }
    // What the driver takes for a hang must not go into one submission.
    const bool heavy = exchange || waits || !run->now.liquid.isEmpty() || !run->now.grains.isEmpty() || !run->now.deformer.isEmpty() || DriverGuard::instance().caution() > 0;
    constexpr std::int64_t MostTogether = 4'000'000; // particles
    const auto stepsAtOnce = [&] { // it may grow meanwhile
        if (heavy || bricks() > VolumeState::Layer || particles > MostTogether) {
            return 1;
        }
        return run->now.volumes.empty() ? 8 : 3;
    };
    bool again = false;
    while (run->now.step < wanted) {
        if (exchange && !meet(*run, recipe, *exchange, submit, error)) {
            if (!error->isEmpty()) {
                return nullptr; // `run` is gone
            }
            // Who solves the bodies has lost what it knew of them.
            if (std::exchange(again, true)) {
                *error = QObject::tr("The rigid bodies and what pushes them did not come together.");
                return nullptr;
            }
            run->pushes = true;
            startOver();
            if (!arrive()) {
                return nullptr;
            }
            continue;
        }
        if (run->now.store) {
            if (!advancePaged(recipe, source, pictures, submit, &run->now, error)) {
                return nullptr; // `run` is gone
            }
            ++steps_;
            continue;
        }
        const bool ok = submit([&](const SimulationSolver::Recording& to, QString* why) {
            frame_ = to.frame;
            SimulationSolver::Pictures shown;
            if (!pictures(to, &shown, why)) {
                return false;
            }
            for (int i = 0; i < stepsAtOnce() && run->now.step < wanted; ++i) {
                if (!solver_.advance(to, recipe, source.step(recipe, run->now.step + 1), shown, &run->now, why)) {
                    return false;
                }
                ++steps_;
                const bool known = std::any_of(run->marks.begin(), run->marks.end(), [&](const Mark& m) { return m.step == run->now.step; });
                Mark made;
                const bool regular = run->now.step % Interval == 0;
                // It may have to go before the next picture. Not in drafts: nobody waits for the GPU then, and the copies would pile up.
                const bool passing = !recipe.mayCoarsen && run->now.step == wanted && crowded_ > 0 && call_ - crowded_ <= Late;
                if ((regular || passing) && !known && save(to, run->now, &made)) {
                    made.passing = !regular;
                    for (auto old = run->marks.begin(); old != run->marks.end();) {
                        if (old->passing) {
                            keep(*old);
                        }
                        old = old->passing ? run->marks.erase(old) : std::next(old);
                    }
                    run->marks.push_back(std::move(made));
                    thin(*run);
                }
            }
            return true;
        }, waits, error);
        if (ok && waits) {
            finished_ = std::max(finished_, frame_);
            if (isShort(run->now)) {
                break; // the caller sees it and asks again
            }
        }
        if (!ok) {
            return nullptr; // `run` is gone
        }
    }
    run->now.content = contentOf(key, run->now.step);
    run->now.particleShare = static_cast<float>(recipe.particleShare);
    run->now.coarser = run->coarser;
    return &run->now;
}

bool SimulationStates::meet(Run& run, const SimulationRecipe& recipe, BodyExchange& exchange, const Submit& submit, QString* error) {
    if (exchange.solved(recipe, run.now.step + 1)) {
        return true;
    }
    const RigidFrameHandle bodies = exchange.solved(recipe, run.now.step);
    if (!bodies) {
        return false;
    }
    if (!submit([&](const SimulationSolver::Recording& to, QString* why) {
            frame_ = to.frame;
            return probe_.record(to, run.now, *recipe.now, *bodies, why);
        }, true, error)) {
        return false;
    }
    run.pushes = true;
    exchange.feed(recipe, run.now.step, probe_.read());
    return exchange.solved(recipe, run.now.step + 1) != nullptr;
}
bool SimulationStates::meet(const SimulationRecipe& recipe, SimulationSource& source, const Submit& submit, QString* error) {
    Run* run = find(recipe.stateKey());
    BodyExchange* const exchange = source.exchange(recipe);
    return !run || !exchange || meet(*run, recipe, *exchange, submit, error);
}

bool SimulationStates::advancePaged(const SimulationRecipe& recipe, SimulationSource& source, const PicturesOf& pictures, const Submit& submit,
                                    SimulationState* state, QString* error) {
    const SimulationStep step = source.step(recipe, state->step + 1);
    SimulationSolver::PagedStep paged;
    const bool begun = submit([&](const SimulationSolver::Recording& to, QString* why) {
        frame_ = to.frame;
        SimulationSolver::Pictures shown;
        return pictures(to, &shown, why) && solver_.beginPaged(to, step, std::move(shown), &paged, why);
    }, false, error);
    if (!begun) {
        return false;
    }
    const bool moved = solver_.advancePaged(paged, recipe, step, state, error);
    return submit([&](const SimulationSolver::Recording& to, QString* why) {
        frame_ = to.frame;
        return moved && solver_.endPaged(to, recipe, step, state, why);
    }, false, error);
}

bool SimulationStates::upload(const SimulationSolver::Recording& to, const SimulationFrame& frame, const DeformableModelHandle& model, SimulationState* out, QString* error) {
    *out = {};
    out->step = frame.step;
    out->particleShare = frame.share;
    for (const SimulationFrame::System& system : frame.systems) {
        out->systems.push_back({0, std::max(system.used, 1), static_cast<std::uint32_t>(system.used), 0.0, false});
    }
    out->pages = frame.pages; // drawn from the file, chunk by chunk
    out->liquid.grid = frame.liquid.grid;
    out->liquid.room = frame.liquid.particles;
    if (!frame.deformer.empty() && (!model || model->stateFloats() != frame.deformer.size())) {
        *error = QObject::tr("The baked deformables belong to another graph.");
        return false;
    }
    out->deformer.model = model;
    if (!solver_.allocate(to, out, error)) {
        return false;
    }
    if (out->store) { // it is only shown
        out->store = nullptr;
        out->pages = std::make_shared<HeldPages>(frame.blocks);
    }
    GpuBuffer staging;
    if (!gpu_.createBuffer(std::max<VkDeviceSize>(out->particles.size, 16), VK_BUFFER_USAGE_TRANSFER_SRC_BIT, SceneGpu::HostMemory, &staging, error)) {
        return false;
    }
    if (out->particles.buffer) {
        auto* words = static_cast<std::uint32_t*>(staging.mapped);
        std::size_t index = 0;
        for (const ParticleSystem& system : out->systems) {
            const auto span = static_cast<std::size_t>(ParticleChunk::spanOf(system.capacity));
            for (std::int32_t from = 0; from < system.used(); from += ParticleChunk::Particles, ++index) {
                const ParticleBlock block = frame.block(index, error);
                if (!block.words) {
                    gpu_.retire(staging, to.frame);
                    return false;
                }
                std::uint32_t* chunk = words + system.base + static_cast<std::size_t>(from / ParticleChunk::Particles) * ParticleChunk::Words;
                for (std::size_t s = 0; s < ParticleChunk::Streams; ++s) {
                    std::copy_n(block.stream(static_cast<int>(s)), block.count, chunk + s * span);
                }
            }
        }
        const VkBufferCopy all{0, 0, out->particles.size};
        vkCmdCopyBuffer(to.command, staging.buffer, out->particles.buffer, 1, &all);
    }
    gpu_.retire(staging, to.frame);
    SimulationSolver::barrier(to.command);
    for (const VolumeFrame& kept : frame.volumes) {
        VolumeState& volume = out->volumes.emplace_back();
        volume.grid = kept.grid;
        if (!volume.isEmpty() && !solver_.volumes().bricks().load(to, kept, &volume, error)) {
            return false;
        }
    }
    return (out->deformer.isEmpty() || solver_.deformer().load(to, frame.deformer, {}, 1.0, &out->deformer, error)) &&
           (out->liquid.isEmpty() || solver_.liquid().load(to, frame.liquid, &out->liquid, error));
}

bool SimulationReader::record(const SimulationSolver::Recording& to, const SimulationState& state, QString* error) {
    step_ = state.step;
    systems_ = state.systems;
    pages_ = state.pages;
    // Of every chunk what is in use.
    std::vector<VkBufferCopy> parts;
    VkDeviceSize particles = 0;
    chunks_.clear();
    for (const ParticleSystem& system : pages_ ? std::vector<ParticleSystem>() : systems_) {
        const auto span = static_cast<VkDeviceSize>(ParticleChunk::spanOf(system.capacity)) * 4;
        for (std::int32_t from = 0; from < system.used(); from += ParticleChunk::Particles) {
            const auto bytes = static_cast<VkDeviceSize>(std::min(system.used() - from, ParticleChunk::Particles)) * 4;
            const VkDeviceSize chunk = (system.base + static_cast<VkDeviceSize>(from / ParticleChunk::Particles) * ParticleChunk::Words) * 4;
            chunks_.push_back(particles);
            for (VkDeviceSize s = 0; s < ParticleChunk::Streams; ++s, particles += bytes) {
                parts.push_back({chunk + s * span, particles, bytes});
            }
        }
    }
    particles = (particles + 15) / 16 * 16;
    volumes_.clear();
    for (const VolumeState& volume : state.volumes) {
        const VkDeviceSize field = volume.isEmpty() ? 0 : sizeOf(volume.scalars, 8);
        Volume& place = volumes_.emplace_back();
        place = {volume.grid, static_cast<bool>(volume.velocity), particles, particles + volume.bricks.size, 0};
        place.velocity = place.scalars + field;
        particles = place.velocity + (place.flows ? field : 0);
    }
    liquidGrid_ = state.liquid.grid;
    liquidRoom_ = state.liquid.room;
    liquid_ = particles;
    std::vector<std::pair<const GpuBuffer*, VkDeviceSize>> liquids;
    VkDeviceSize bytes = liquid_;
    if (!state.liquid.isEmpty()) {
        for (const auto& [part, size] : {std::pair(&state.liquid.head, VkDeviceSize(sizeof(LiquidFrame::counts))), std::pair(&state.liquid.flow, state.liquid.flow.size),
                                         std::pair(&state.liquid.level, state.liquid.level.size), std::pair(&state.liquid.particles, state.liquid.particles.size)}) {
            liquids.emplace_back(part, size);
            bytes += size;
        }
    }
    deformer_ = bytes;
    deformerFloats_ = state.deformer.isEmpty() ? 0 : state.deformer.model->stateFloats();
    if (deformerFloats_ > 0) {
        liquids.emplace_back(&state.deformer.state, deformerFloats_ * sizeof(float));
        bytes += deformerFloats_ * sizeof(float);
    }
    bytes = std::max<VkDeviceSize>(bytes, 16);
    if (host_.size < bytes) {
        gpu_.destroy(host_);
        if (!gpu_.createBuffer(bytes, VK_BUFFER_USAGE_TRANSFER_DST_BIT, SceneGpu::HostMemory, &host_, error, VK_MEMORY_PROPERTY_HOST_CACHED_BIT)) {
            return false;
        }
    }
    SimulationSolver::barrier(to.command);
    if (!parts.empty()) {
        vkCmdCopyBuffer(to.command, state.particles.buffer, host_.buffer, static_cast<std::uint32_t>(parts.size()), parts.data());
    }
    for (std::size_t i = 0; i < volumes_.size(); ++i) {
        const VolumeState& volume = state.volumes[i];
        if (volume.isEmpty()) {
            continue;
        }
        const VkBufferCopy list{0, volumes_[i].list, volume.bricks.size};
        vkCmdCopyBuffer(to.command, volume.bricks.buffer, host_.buffer, 1, &list);
        const VkBufferImageCopy scalars = wholeOf(volume.scalars, volumes_[i].scalars);
        vkCmdCopyImageToBuffer(to.command, volume.scalars.image, VK_IMAGE_LAYOUT_GENERAL, host_.buffer, 1, &scalars);
        if (volumes_[i].flows) {
            const VkBufferImageCopy velocity = wholeOf(volume.velocity, volumes_[i].velocity);
            vkCmdCopyImageToBuffer(to.command, volume.velocity.image, VK_IMAGE_LAYOUT_GENERAL, host_.buffer, 1, &velocity);
        }
    }
    VkDeviceSize place = liquid_;
    for (const auto& [part, size] : liquids) {
        const VkBufferCopy region{0, place, size};
        vkCmdCopyBuffer(to.command, part->buffer, host_.buffer, 1, &region);
        place += size;
    }
    VkMemoryBarrier toHost{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
    toHost.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    toHost.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
    vkCmdPipelineBarrier(to.command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &toHost, 0, nullptr, 0, nullptr);
    return true;
}

void SimulationReader::readLiquid(LiquidFrame* out) const {
    out->grid = liquidGrid_;
    const auto* words = reinterpret_cast<const std::uint32_t*>(static_cast<const unsigned char*>(host_.mapped) + liquid_);
    std::copy_n(words, out->counts.size(), out->counts.begin());
    const std::size_t cells = liquidGrid_.voxels();
    const auto* flow = reinterpret_cast<const float*>(words + out->counts.size());
    const float* level = flow + cells * 3;
    const std::uint32_t* streams = words + out->counts.size() + cells * 4;
    out->particles = static_cast<std::int32_t>(std::min(out->counts[0], static_cast<std::uint32_t>(liquidRoom_)));
    const auto count = static_cast<std::size_t>(out->particles);
    out->words.resize(count * LiquidParticles::Words);
    parallelFor(LiquidParticles::Words, [&](int from, int to) {
        for (int s = from; s < to; ++s) {
            std::copy_n(streams + static_cast<std::size_t>(s) * static_cast<std::size_t>(liquidRoom_), count, out->words.data() + static_cast<std::size_t>(s) * count);
        }
    }, 1);
    const std::int32_t* size = liquidGrid_.size;
    const int across = size[0] / B;
    const int up = size[1] / B;
    const auto rowOf = [&](int brick, int row) {
        const auto x = static_cast<std::size_t>(brick % across * B);
        const auto y = static_cast<std::size_t>(brick / across % up * B + row % B);
        const auto z = static_cast<std::size_t>(brick / (across * up) * B + row / B);
        return x + static_cast<std::size_t>(size[0]) * (y + static_cast<std::size_t>(size[1]) * z);
    };
    constexpr float Far = 500.0F; // no liquid near it
    std::vector<std::uint8_t> holds(cells / (std::size_t(B) * B * B), 0);
    parallelFor(static_cast<int>(holds.size()), [&](int from, int to) {
        for (int brick = from; brick < to; ++brick) {
            for (int row = 0; row < B * B && !holds[static_cast<std::size_t>(brick)]; ++row) {
                const float* first = level + rowOf(brick, row);
                holds[static_cast<std::size_t>(brick)] = std::any_of(first, first + B, [](float d) { return d < Far; }) ? 1 : 0;
            }
        }
    }, 256);
    for (std::size_t brick = 0; brick < holds.size(); ++brick) {
        if (holds[brick]) {
            out->bricks.push_back(static_cast<std::int32_t>(brick));
        }
    }
    constexpr std::size_t Numbers = std::size_t(B) * B * B * 4;
    out->cells.resize(out->bricks.size() * Numbers);
    parallelFor(static_cast<int>(out->bricks.size()), [&](int from, int to) {
        for (int i = from; i < to; ++i) {
            float* target = out->cells.data() + static_cast<std::size_t>(i) * Numbers;
            for (int row = 0; row < B * B; ++row) {
                const std::size_t first = rowOf(out->bricks[static_cast<std::size_t>(i)], row);
                for (std::size_t x = 0; x < static_cast<std::size_t>(B); ++x, target += 4) {
                    target[0] = flow[first + x];
                    target[1] = flow[first + x + cells];
                    target[2] = flow[first + x + cells * 2];
                    target[3] = level[first + x];
                }
            }
        }
    }, 64);
}

void SimulationReader::read(SimulationFrame* out) const {
    *out = {};
    out->step = step_;
    const auto* host = static_cast<const unsigned char*>(host_.mapped);
    for (const ParticleSystem& system : systems_) {
        out->systems.push_back({system.capacity, system.used()});
    }
    out->pages = pages_;
    const std::vector<std::int32_t> counts = pages_ ? std::vector<std::int32_t>() : out->blockCounts();
    out->blocks.resize(counts.size());
    parallelFor(static_cast<int>(counts.size()), [&](int from, int to) {
        for (int i = from; i < to; ++i) {
            const auto c = static_cast<std::size_t>(i);
            const std::size_t words = static_cast<std::size_t>(counts[c]) * ParticleChunk::Streams;
            std::shared_ptr<std::uint32_t> copy(new std::uint32_t[words], std::default_delete<std::uint32_t[]>());
            std::memcpy(copy.get(), host + chunks_[c], words * sizeof(std::uint32_t));
            out->blocks[c] = {counts[c], counts[c], std::move(copy)};
        }
    }, 1);
    if (!liquidGrid_.isEmpty()) {
        readLiquid(&out->liquid);
    }
    const auto* bent = reinterpret_cast<const float*>(host + deformer_);
    out->deformer.assign(bent, bent + deformerFloats_);
    out->volumes.resize(volumes_.size());
    for (std::size_t i = 0; i < volumes_.size(); ++i) {
        if (!volumes_[i].grid.isEmpty()) {
            readVolume(volumes_[i], &out->volumes[i]);
        }
    }
}

void SimulationReader::readVolume(const Volume& volume, VolumeFrame* out) const {
    const auto* host = static_cast<const unsigned char*>(host_.mapped);
    const auto* head = reinterpret_cast<const VolumeBricks::Head*>(host + volume.list);
    const auto* rows = reinterpret_cast<const VolumeBricks::Row*>(head + 1);
    const std::int32_t across = volume.grid.size[0] / B;
    const std::int32_t up = volume.grid.size[1] / B;
    constexpr std::size_t RowBytes = std::size_t(B) * 8;
    // Where a row of cells of a brick lies in a copy of its atlas.
    const auto rowOf = [](std::uint32_t slot, int row) {
        constexpr std::size_t Width = std::size_t(VolumeState::Across) * B;
        const std::size_t x = slot % VolumeState::Across * static_cast<std::size_t>(B);
        const std::size_t y = slot / VolumeState::Across % VolumeState::Across * static_cast<std::size_t>(B) + static_cast<std::size_t>(row % B);
        const std::size_t z = slot / VolumeState::Layer * static_cast<std::size_t>(B) + static_cast<std::size_t>(row / B);
        return (x + Width * (y + Width * z)) * 8;
    };
    std::vector<std::pair<std::int32_t, std::uint32_t>> bricks(head->used); // where, slot
    std::vector<std::uint8_t> holds(bricks.size(), 0);
    parallelFor(static_cast<int>(bricks.size()), [&](int from, int to) {
        for (int i = from; i < to; ++i) {
            const auto b = static_cast<std::size_t>(i);
            const std::uint32_t at = rows[i].brick;
            bricks[b] = {static_cast<std::int32_t>(at & 1023U) + across * (static_cast<std::int32_t>(at >> 10U & 1023U) + up * static_cast<std::int32_t>(at >> 20U)), rows[i].slot};
            std::uint64_t any = 0;
            for (int row = 0; row < B * B && any == 0; ++row) {
                std::uint64_t cells[B];
                std::memcpy(cells, host + volume.scalars + rowOf(rows[i].slot, row), sizeof cells);
                for (const std::uint64_t cell : cells) {
                    any |= cell;
                }
            }
            holds[b] = any != 0 ? 1 : 0;
        }
    }, 256);
    std::size_t kept = 0;
    for (std::size_t i = 0; i < bricks.size(); ++i) {
        if (holds[i]) {
            bricks[kept++] = bricks[i];
        }
    }
    bricks.resize(kept);
    std::sort(bricks.begin(), bricks.end()); // whatever place the GPU gave them
    out->grid = volume.grid;
    out->bricks.resize(kept);
    out->scalars.resize(kept * VolumeFrame::BrickBytes / 2);
    out->velocity.resize(volume.flows ? out->scalars.size() : 0);
    parallelFor(static_cast<int>(kept), [&](int from, int to) {
        for (int i = from; i < to; ++i) {
            const auto b = static_cast<std::size_t>(i);
            out->bricks[b] = bricks[b].first;
            for (int row = 0; row < B * B; ++row) {
                const std::size_t target = b * VolumeFrame::BrickBytes + static_cast<std::size_t>(row) * RowBytes;
                const std::size_t source = rowOf(bricks[b].second, row);
                std::memcpy(reinterpret_cast<unsigned char*>(out->scalars.data()) + target, host + volume.scalars + source, RowBytes);
                if (volume.flows) {
                    std::memcpy(reinterpret_cast<unsigned char*>(out->velocity.data()) + target, host + volume.velocity + source, RowBytes);
                }
            }
        }
    }, 64);
}
