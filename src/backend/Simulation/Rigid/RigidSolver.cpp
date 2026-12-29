#include "RigidSolver.h"

#include "backend/Concurrency/Parallel.h"

#include <algorithm>
#include <cstring>

namespace {

struct HeapBlock final : FrameBufferBlock {
    explicit HeapBlock(std::size_t bytes) : memory(new std::uint8_t[bytes]) {
        data = memory.get();
        size = bytes;
    }
    std::unique_ptr<std::uint8_t[]> memory;
};
class HeapAllocator final : public FrameBufferAllocator {
public:
    std::shared_ptr<FrameBufferBlock> allocate(std::size_t bytes) override { return std::make_shared<HeapBlock>(bytes); }
};

// The parts of a frame one after the other in a block, there and back.
template <typename Row>
std::uint8_t* pack(std::uint8_t* to, const std::vector<Row>& rows) {
    if (!rows.empty()) {
        std::memcpy(to, static_cast<const void*>(rows.data()), rows.size() * sizeof(Row));
    }
    return to + rows.size() * sizeof(Row);
}
template <typename Row>
const std::uint8_t* unpack(const std::uint8_t* from, std::size_t count, std::vector<Row>* rows) {
    rows->resize(count);
    if (count > 0) {
        std::memcpy(static_cast<void*>(rows->data()), from, count * sizeof(Row));
    }
    return from + count * sizeof(Row);
}

} // namespace

RigidSolver::RigidSolver(SceneAssetCache& assets, SimulationStore& bakes) : assets_(assets), bakes_(bakes), memory_(MemoryTierManager::shared()) {}

RigidSolver::~RigidSolver() {
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        stop_ = true;
    }
    wake_.notify_all();
    if (worker_.joinable()) {
        worker_.join();
    }
}

void RigidSolver::setImport(const SceneImportOptions& import) {
    const std::lock_guard<std::mutex> lock(mutex_);
    if (import.assumed != import_.assumed || import.computeMissingNormals != import_.computeMissingNormals) {
        runs_.clear();
    }
    import_ = import;
}

QString RigidSolver::takeError() {
    const std::lock_guard<std::mutex> lock(mutex_);
    return std::exchange(error_, QString());
}

std::shared_ptr<RigidSolver::Run> RigidSolver::runOf(const SimulationRecipe& recipe) {
    const SimulationStore::Bake bake = bakes_.find(recipe.bake);
    const bool baked = bake && bake.bodies;
    const bool twoWay = !baked && isTwoWay(*recipe.now);
    const std::uint64_t key = twoWay ? recipe.stateKey() : bake ? recipe.bake : recipe.identity; // a draft flows otherwise
    const std::lock_guard<std::mutex> lock(mutex_);
    const auto known = std::find_if(runs_.begin(), runs_.end(), [&](const auto& run) { return run->key == key && run->baked == baked; });
    if (known != runs_.end()) {
        changes_ += known != runs_.begin() ? 1 : 0;
        (*known)->used = changes_;
        runs_.splice(runs_.begin(), runs_, known);
        return runs_.front();
    }
    auto run = std::make_shared<Run>();
    run->key = key;
    run->baked = baked;
    run->twoWay = twoWay;
    run->used = ++changes_;
    run->scene = std::make_unique<RigidScene>(assets_, import_);
    runs_.push_front(run);
    while (runs_.size() > KeptRuns && runs_.back()->used + Late < changes_) {
        runs_.pop_back();
    }
    return run;
}

bool RigidSolver::find(Run& run, std::int32_t step, RigidFrameHandle* out, bool wait) {
    const std::lock_guard<std::mutex> lock(run.mutex);
    if (run.empty) {
        auto none = std::make_shared<RigidFrame>();
        none->step = step;
        none->layout = std::make_shared<const RigidLayout>();
        *out = std::move(none);
        return true;
    }
    if (run.baked && run.bakedStep == step && run.bakedFrame) {
        *out = run.bakedFrame;
        return true;
    }
    if (step < 0 || static_cast<std::size_t>(step) >= run.frames.size()) {
        return false;
    }
    const Stored& stored = run.frames[static_cast<std::size_t>(step)];
    if (stored.frame) {
        *out = stored.frame;
        return true;
    }
    const TierBlock::Data data = wait ? stored.block.acquire() : stored.block.tryAcquire();
    if (!data) {
        return false;
    }
    auto frame = std::make_shared<RigidFrame>();
    frame->step = step;
    frame->layout = stored.layout;
    unpack(unpack(unpack(data->data, stored.motions, &frame->motions), stored.events, &frame->events), stored.yields, &frame->yields);
    *out = std::move(frame);
    return true;
}

void RigidSolver::store(Run& run, RigidFrame frame) {
    Stored stored;
    const std::size_t bytes = frame.bytes();
    if (bytes >= LargeFrame) {
        auto block = std::make_shared<HeapBlock>(bytes);
        pack(pack(pack(block->data, frame.motions), frame.events), frame.yields);
        static const auto heap = std::make_shared<HeapAllocator>();
        stored.block = memory_->put(std::move(block), bytes, heap);
        stored.layout = frame.layout;
        stored.motions = frame.motions.size();
        stored.events = frame.events.size();
        stored.yields = frame.yields.size();
    }
    if (!stored.block) {
        stored.frame = std::make_shared<const RigidFrame>(std::move(frame));
    }
    const std::lock_guard<std::mutex> lock(run.mutex);
    run.frames.push_back(std::move(stored));
}

RigidFrameHandle RigidSolver::solve(Run& run, const SimulationRecipe& recipe, std::int32_t step) {
    const std::lock_guard<std::mutex> solving(run.solving);
    RigidFrameHandle found;
    if (find(run, step, &found, true)) {
        return found; // somebody else was here meanwhile
    }
    if (run.baked) {
        QString error;
        found = bakes_.loadBodies(run.key, step, &error);
        if (found) {
            const std::lock_guard<std::mutex> lock(run.mutex);
            run.bakedStep = step;
            run.bakedFrame = found;
            return found;
        }
        const std::lock_guard<std::mutex> lock(mutex_);
        error_ = error; // damaged: solved instead, and said
    }
    if (!run.world || static_cast<std::size_t>(step) < run.frames.size()) { // new, or the drive lost a frame
        {
            const std::lock_guard<std::mutex> lock(run.mutex);
            run.frames.clear();
        }
        RigidWorldSetup setup = run.scene->setup(recipe, recipe.timeline->at(recipe.start));
        if (setup.objects.empty()) {
            {
                const std::lock_guard<std::mutex> lock(run.mutex);
                run.empty = true;
            }
            find(run, step, &found, true);
            return found;
        }
        run.world = std::make_unique<RigidWorld>(std::move(setup));
        store(run, run.world->frame());
        run.flowStep = -1;
    }
    for (auto next = static_cast<std::int32_t>(run.frames.size()); next <= step; ++next) {
        if (run.twoWay && run.flowStep != next - 1) {
            return nullptr;
        }
        RigidDrive drive = run.scene->drive(recipe, recipe.timeline->at(recipe.start + next), next);
        drive.flows = std::move(run.flows);
        run.flows.clear();
        run.flowStep = -1;
        store(run, run.world->step(drive));
    }
    return find(run, step, &found, true) ? found : nullptr;
}

namespace {
bool hasBodies(const SimulationRecipe& recipe, std::int32_t step) { return step >= 0 && recipe.timeline && recipe.now && recipe.now->rigid.solver >= 0; }
} // namespace

RigidFrameHandle RigidSolver::reached(Run& run, const SimulationRecipe& recipe, std::int32_t step, const Advance& advance, const std::function<bool()>& goesOn) {
    RigidFrameHandle found;
    if (find(run, step, &found, true) || (found = solve(run, recipe, step))) {
        return found;
    }
    return advance && advance(recipe, step - 1, goesOn) ? solve(run, recipe, step) : nullptr;
}

RigidFrameHandle RigidSolver::frame(const SimulationRecipe& recipe, std::int32_t step, const Advance& advance) {
    return hasBodies(recipe, step) ? reached(*runOf(recipe), recipe, step, advance, [] { return true; }) : nullptr;
}

RigidFrameHandle RigidSolver::solved(const SimulationRecipe& recipe, std::int32_t step) { return frame(recipe, step, nullptr); }

void RigidSolver::feed(const SimulationRecipe& recipe, std::int32_t step, std::vector<RigidFlow> flows) {
    const std::shared_ptr<Run> run = runOf(recipe);
    const std::lock_guard<std::mutex> solving(run->solving);
    if (run->twoWay && run->flowStep != step && run->frames.size() == static_cast<std::size_t>(step) + 1) {
        run->flows = std::move(flows);
        run->flowStep = step;
    }
}

void RigidSolver::forget(const SimulationRecipe& recipe) {
    const std::shared_ptr<Run> run = runOf(recipe);
    const std::lock_guard<std::mutex> solving(run->solving);
    const std::lock_guard<std::mutex> lock(run->mutex);
    if (run->twoWay) {
        run->world.reset();
        run->frames.clear();
        run->flows.clear();
        run->flowStep = -1;
    }
}

bool RigidSolver::tryFrame(const SimulationRecipe& recipe, std::int32_t step, Advance advance, RigidFrameHandle* out) {
    out->reset();
    if (!hasBodies(recipe, step)) {
        return true;
    }
    const std::shared_ptr<Run> run = runOf(recipe);
    if (find(*run, step, out, false)) {
        return true;
    }
    const std::lock_guard<std::mutex> lock(mutex_);
    wanted_ = std::make_shared<const SimulationRecipe>(recipe);
    wantedStep_ = step;
    wantedBy_ = std::move(advance);
    if (!worker_.joinable()) {
        worker_ = std::thread([this] { work(); });
    }
    wake_.notify_all();
    return false;
}

void RigidSolver::work() {
    lowerThreadPriority();
    std::unique_lock<std::mutex> lock(mutex_);
    while (true) {
        wake_.wait(lock, [this] { return stop_ || wanted_; });
        if (stop_) {
            return;
        }
        const std::shared_ptr<const SimulationRecipe> recipe = std::exchange(wanted_, nullptr);
        const std::int32_t step = wantedStep_;
        const Advance advance = std::exchange(wantedBy_, nullptr);
        lock.unlock();
        // In short stretches, so the end of the program or another wish does not wait long.
        const std::shared_ptr<Run> run = runOf(*recipe);
        const auto goesOn = [this] {
            const std::lock_guard<std::mutex> check(mutex_);
            return !stop_ && !wanted_;
        };
        for (std::int32_t next = run->baked ? step : 0; next <= step && goesOn(); ++next) {
            RigidFrameHandle found;
            if (!find(*run, next, &found, false) && !reached(*run, *recipe, next, advance, goesOn)) {
                break;
            }
        }
        lock.lock();
    }
}
