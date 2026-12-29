#include "SimulationMeshCache.h"

#include "backend/Concurrency/Parallel.h"
#include "backend/Scene3D/Model/Hash64.h"

#include <algorithm>
#include <utility>

SimulationMeshCache::Wish SimulationMeshCache::Wish::of(const SimulationRecipe& recipe, const std::vector<ScenePicture>& pictures, std::uint64_t baked) {
    Hasher64 hasher(recipe.stateKey());
    hasher.add(std::min(recipe.step, recipe.last));
    hasher.add(baked);
    if (recipe.now->liquid.isSeen()) {
        const std::vector<float>& values = recipe.now->rows[static_cast<std::size_t>(recipe.now->liquid.surface)].values;
        hasher.addBytes(values.data(), LiquidSurfaceValues::Look * sizeof(float));
    }
    return {std::make_shared<const SimulationRecipe>(recipe), pictures, hasher.value()};
}

SimulationMeshCache::~SimulationMeshCache() {
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        stop_ = true;
    }
    wake_.notify_all();
    if (worker_.joinable()) {
        worker_.join();
    }
}

SimulationMeshesHandle SimulationMeshCache::find(std::uint64_t content) {
    const auto found = std::find_if(entries_.begin(), entries_.end(), [content](const Entry& e) { return e.content == content; });
    if (found == entries_.end()) {
        return nullptr;
    }
    entries_.splice(entries_.begin(), entries_, found);
    return entries_.front().surface;
}

SimulationMeshesHandle SimulationMeshCache::made(const Wish& wish, const std::function<bool()>& goesOn) {
    const std::lock_guard<std::mutex> alone(making_);
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        if (SimulationMeshesHandle known = find(wish.content)) { // by whoever was at it before
            return known;
        }
    }
    QString error;
    SimulationMeshesHandle surface = make_(wish, goesOn, &error);
    const std::lock_guard<std::mutex> lock(mutex_);
    error_ = error.isEmpty() ? error_ : error;
    if (surface) {
        entries_.push_front({wish.content, wish.recipe->stateKey(), surface});
        entries_.resize(std::min(entries_.size(), Kept));
    } else if (!error.isEmpty()) {
        failed_ = wish.content;
    }
    return surface;
}

SimulationMeshesHandle SimulationMeshCache::get(const Wish& wish) {
    return made(wish, [] { return true; });
}

bool SimulationMeshCache::tryGet(const Wish& wish, std::function<void()> ready, SimulationMeshesHandle* out) {
    const std::lock_guard<std::mutex> lock(mutex_);
    *out = find(wish.content);
    if (*out || failed_ == wish.content) {
        return true;
    }
    const std::uint64_t simulation = wish.recipe->stateKey();
    const auto last = std::find_if(entries_.begin(), entries_.end(), [simulation](const Entry& e) { return e.simulation == simulation; });
    *out = last == entries_.end() ? nullptr : last->surface;
    wanted_ = std::make_unique<const Wish>(wish);
    ready_ = std::move(ready);
    if (!worker_.joinable()) {
        worker_ = std::thread([this] { work(); });
    }
    wake_.notify_all();
    return false;
}

QString SimulationMeshCache::takeError() {
    const std::lock_guard<std::mutex> lock(mutex_);
    return std::exchange(error_, {});
}

void SimulationMeshCache::work() {
    lowerThreadPriority();
    std::unique_lock<std::mutex> lock(mutex_);
    while (true) {
        wake_.wait(lock, [this] { return stop_ || wanted_; });
        if (stop_) {
            return;
        }
        const std::unique_ptr<const Wish> wish = std::move(wanted_);
        lock.unlock();
        const SimulationRecipe& own = *wish->recipe;
        const SimulationMeshesHandle surface = made(*wish, [&] {
            // A later step of the same simulation passes this one: what is begun is shown,
            // else playing a slow one would show nothing at all.
            const std::lock_guard<std::mutex> check(mutex_);
            return !stop_ && (!wanted_ || (wanted_->recipe->stateKey() == own.stateKey() && wanted_->recipe->step >= own.step));
        });
        lock.lock();
        if (ready_ && !stop_ && (surface || failed_ == wish->content)) {
            const std::function<void()> ready = ready_;
            lock.unlock();
            ready();
            lock.lock();
        }
    }
}
