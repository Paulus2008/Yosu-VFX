#include "OfxRenderer.h"

#include "Host/OfxInstance.h"

#include "backend/Concurrency/Parallel.h"
#include "backend/RenderCore/Frames/StoredFrame.h"

#include <algorithm>

namespace {
constexpr std::size_t MostInstances = 32;
constexpr double BudgetShare = 0.25; // of the memory all caches share
} // namespace

OfxRenderer::OfxRenderer(std::shared_ptr<VulkanContext> context, VulkanContext::Queue queue, std::shared_ptr<VulkanHostFramePool> memory)
    : context_(std::move(context)), memory_(std::move(memory)), readback_(context_, queue), worker_([this] { work(); }) {}

OfxRenderer::~OfxRenderer() {
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        closing_.store(true);
    }
    changed_.notify_all();
    worker_.join();
}

OfxRenderer::Frame OfxRenderer::frameOf(Entry& entry) {
    entry.lastUsed = ++uses_;
    return storedFrame(entry.block, entry.size, entry.live);
}

bool OfxRenderer::find(std::uint64_t identity, Result* result) {
    const std::lock_guard<std::mutex> lock(mutex_);
    const auto found = std::find_if(entries_.begin(), entries_.end(), [identity](const Entry& entry) { return entry.identity == identity; });
    if (found == entries_.end()) {
        return false;
    }
    *result = {found->error.isEmpty() ? frameOf(*found) : nullptr, found->error, true};
    return result->frame || !result->error.isEmpty();
}

OfxRenderer::Result OfxRenderer::render(Job job) {
    const std::uint64_t identity = job.identity;
    std::unique_lock<std::mutex> lock(mutex_);
    tasks_.push_front({std::move(job), nullptr});
    changed_.notify_all();
    Result result;
    changed_.wait(lock, [&] {
        const auto found = std::find_if(entries_.begin(), entries_.end(), [identity](const Entry& entry) { return entry.identity == identity; });
        if (found == entries_.end()) {
            return closing_.load();
        }
        result = {found->error.isEmpty() ? frameOf(*found) : nullptr, found->error, true};
        return result.frame || !result.error.isEmpty();
    });
    return result;
}

OfxRenderer::Result OfxRenderer::start(Job job, std::function<void()> ready) {
    const std::uint64_t node = job.recipe->node;
    const std::uint64_t identity = job.identity;
    const std::lock_guard<std::mutex> lock(mutex_);
    if (current_ != identity) {
        // Only the newest wish of a node counts; the one under way is finished, or a
        // plugin slower than the playback would never show anything.
        tasks_.erase(std::remove_if(tasks_.begin(), tasks_.end(), [node](const Task& task) { return task.ready && task.job.recipe->node == node; }), tasks_.end());
        tasks_.push_back({std::move(job), std::move(ready)});
        changed_.notify_all();
    }
    Entry* last = nullptr;
    for (Entry& entry : entries_) {
        last = entry.node == node && entry.error.isEmpty() && (!last || entry.lastUsed > last->lastUsed) ? &entry : last;
    }
    return {last ? frameOf(*last) : nullptr, {}, false};
}

void OfxRenderer::trim() {
    std::uint64_t bytes = 0;
    for (const Entry& entry : entries_) {
        bytes += entry.bytes;
    }
    const auto budget = static_cast<std::uint64_t>(static_cast<double>(tiers_->capacity()) * BudgetShare);
    while (entries_.size() > 1 && (bytes > budget || entries_.size() > 1024)) {
        const auto oldest = std::min_element(entries_.begin(), entries_.end(), [](const Entry& a, const Entry& b) { return a.lastUsed < b.lastUsed; });
        bytes -= oldest->bytes;
        entries_.erase(oldest);
    }
}

void OfxRenderer::work() {
    lowerThreadPriority(); // never against the sound or the viewer
    std::unique_lock<std::mutex> lock(mutex_);
    for (;;) {
        changed_.wait(lock, [this] { return closing_.load() || !tasks_.empty(); });
        if (closing_.load()) {
            break;
        }
        Task task = std::move(tasks_.front());
        tasks_.pop_front();
        const std::uint64_t identity = task.job.identity;
        const auto known = std::find_if(entries_.begin(), entries_.end(), [identity](const Entry& entry) { return entry.identity == identity; });
        if (known != entries_.end()) {
            // On the drive; wait for it here, where nobody minds.
            lock.unlock();
            const TierBlock::Data data = known->error.isEmpty() ? known->block.acquire() : nullptr; // only this thread removes entries
            lock.lock();
            if (data || !known->error.isEmpty()) {
                const Frame held = data ? frameOf(*known) : nullptr;
                changed_.notify_all();
                lock.unlock();
                if (task.ready) {
                    task.ready();
                }
                lock.lock();
                continue;
            }
            entries_.erase(known);
        }
        current_ = identity;
        lock.unlock();
        Entry made;
        made.identity = identity;
        made.node = task.job.recipe->node;
        std::shared_ptr<FrameBufferBlock> block = compute(task.job, &made.size, &made.error);
        Frame held; // so that nobody has to wait for the drive right away
        if (block) {
            made.bytes = static_cast<std::size_t>(made.size.width()) * static_cast<std::size_t>(made.size.height()) * 16;
            made.block = tiers_->put(std::move(block), made.bytes, memory_ ? memory_ : own_);
            made.error = made.block ? QString() : QStringLiteral("There is no memory for the picture.");
        }
        task.job.pictures.clear();
        lock.lock();
        current_ = 0;
        entries_.push_back(std::move(made));
        held = entries_.back().error.isEmpty() ? frameOf(entries_.back()) : nullptr;
        trim();
        changed_.notify_all();
        if (task.ready) {
            lock.unlock();
            task.ready();
            lock.lock();
        }
    }
    lock.unlock();
    changed_.notify_all();
    running_.clear(); // instances live and die on this thread
}

std::shared_ptr<FrameBufferBlock> OfxRenderer::allocate(std::size_t bytes) {
    std::shared_ptr<FrameBufferBlock> block = memory_ ? memory_->allocate(bytes) : nullptr;
    if (!block) {
        own_ = own_ ? own_ : std::make_shared<VulkanHostFramePool>(context_);
        block = own_->allocate(bytes);
    }
    return block;
}

OfxInstance* OfxRenderer::instanceFor(const OfxRecipe& recipe, QString* error) {
    const auto found = std::find_if(running_.begin(), running_.end(), [&](const Running& each) { return each.node == recipe.node && each.plugin->file == recipe.plugin->file && each.plugin->id == recipe.plugin->id && each.plugin->major == recipe.plugin->major && each.plugin->minor == recipe.plugin->minor; });
    if (found != running_.end()) {
        found->lastUsed = ++instanceUses_;
        return found->instance.get();
    }
    std::unique_ptr<OfxInstance> made = OfxInstance::create(recipe.plugin, error);
    if (!made) {
        return nullptr;
    }
    if (running_.size() >= MostInstances) {
        running_.erase(std::min_element(running_.begin(), running_.end(), [](const Running& a, const Running& b) { return a.lastUsed < b.lastUsed; }));
    }
    running_.push_back({recipe.node, recipe.plugin, std::move(made), ++instanceUses_});
    return running_.back().instance.get();
}

std::shared_ptr<FrameBufferBlock> OfxRenderer::compute(const Job& job, QSize* size, QString* error) {
    const OfxRecipe& recipe = *job.recipe;
    std::vector<std::shared_ptr<FrameBufferBlock>> blocks(job.pictures.size());
    *size = QSize();
    for (std::size_t row = 0; row < job.pictures.size(); ++row) {
        const std::shared_ptr<const DeviceImage>& image = job.pictures[row];
        if (!image) {
            continue;
        }
        if (image->bitsPerChannel() != 32) {
            *error = QStringLiteral("The picture is not RGBA32F.");
            return nullptr;
        }
        blocks[row] = memory_ ? readback_.read(*image, *memory_, error) : nullptr;
        if (!blocks[row]) {
            error->clear();
            own_ = own_ ? own_ : std::make_shared<VulkanHostFramePool>(context_);
            blocks[row] = readback_.read(*image, *own_, error);
        }
        if (!blocks[row]) {
            return nullptr;
        }
        *size = size->isEmpty() ? image->size() : *size;
    }
    *size = size->isEmpty() ? job.size : *size;
    const std::shared_ptr<FrameBufferBlock> output = allocate(static_cast<std::size_t>(size->width()) * static_cast<std::size_t>(size->height()) * 16);
    OfxInstance* instance = output ? instanceFor(recipe, error) : nullptr;
    if (!instance) {
        *error = error->isEmpty() ? QStringLiteral("There is no memory for the picture.") : *error;
        return nullptr;
    }
    const auto pixelsOf = [&](std::int32_t row) -> OfxPixels {
        const std::shared_ptr<FrameBufferBlock> block = row >= 0 ? blocks[static_cast<std::size_t>(row)] : nullptr;
        const QSize shape = block ? job.pictures[static_cast<std::size_t>(row)]->size() : QSize(0, 0);
        return {block ? reinterpret_cast<float*>(block->data) : nullptr, shape.width(), shape.height()};
    };
    std::vector<OfxPixels> inputs;
    std::vector<OfxPixels> others;
    for (const std::int32_t row : recipe.clips) {
        inputs.push_back(pixelsOf(row));
    }
    for (const OfxFrameInput& other : recipe.others) {
        others.push_back(pixelsOf(other.row));
    }
    return instance->render(recipe, inputs, others, {reinterpret_cast<float*>(output->data), size->width(), size->height()}, closing_, error) ? output : nullptr;
}
