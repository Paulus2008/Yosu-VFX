#include "PathTracer.h"

#include "backend/Concurrency/Parallel.h"
#include "backend/RenderCore/Device/DriverGuard.h"
#include "backend/RenderCore/Frames/StoredFrame.h"

#include <QLoggingCategory>

#include <algorithm>
#include <chrono>

Q_LOGGING_CATEGORY(lcPathTracer, "fx.pathtracer")

namespace {
constexpr double BudgetShare = 0.25;  // of the memory all caches share
constexpr double ShortSlice = 6.0;    // milliseconds of the GPU, next to a viewer
constexpr double LongSlice = 50.0;    // for an export
constexpr double LeastSlice = 2.0;    // after crashes of the driver
constexpr std::size_t MostNewest = 8; // nodes with a picture on the GPU
constexpr std::size_t MostEntries = 1024;

std::shared_ptr<const VideoFrameDescriptor> describe(std::shared_ptr<const DeviceImage> image) {
    auto frame = std::make_shared<VideoFrameDescriptor>();
    frame->size = image->size();
    frame->pixelLayout = VideoFrameDescriptor::PixelLayout::PackedRgba;
    frame->sampleBits = image->bitsPerChannel();
    frame->colorState = VideoFrameDescriptor::ColorState::Working;
    frame->deviceImage = std::move(image);
    return frame;
}
} // namespace

PathTracer::PathTracer(std::shared_ptr<VulkanContext> context, VulkanContext::Queue queue, std::shared_ptr<VulkanHostFramePool> memory, bool byGpu)
    : context_(std::move(context)), queue_(queue), memory_(std::move(memory)), byGpu_(byGpu), readback_(context_, queue), worker_([this] { work(); }) {}

PathTracer::~PathTracer() { close(); }

void PathTracer::close() {
    if (!worker_.joinable()) {
        return;
    }
    {
        const std::lock_guard<std::mutex> lock(mutex_);
        closing_.store(true);
    }
    changed_.notify_all();
    worker_.join();
}

std::shared_ptr<PathTracer::Finished> PathTracer::finish() {
    close();
    auto finished = std::make_shared<Finished>();
    for (Entry& entry : entries_) {
        if (entry.block) {
            entry.live.reset(); // may be on the GPU
            finished->entries.push_back(std::move(entry));
        }
    }
    entries_.clear();
    return finished;
}

void PathTracer::adopt(std::shared_ptr<Finished> finished) {
    const std::lock_guard<std::mutex> lock(mutex_);
    for (Entry& entry : finished->entries) {
        entry.lastUsed = ++uses_;
        entries_.push_back(std::move(entry));
    }
}

PathTracer::Statistics PathTracer::statistics() const {
    const std::lock_guard<std::mutex> lock(mutex_);
    return statistics_;
}

std::vector<PathTracer::Entry>::iterator PathTracer::entryOf(std::uint64_t identity) {
    return std::find_if(entries_.begin(), entries_.end(), [identity](const Entry& entry) { return entry.identity == identity; });
}

PathTracer::Frame PathTracer::frameOf(Entry& entry) {
    entry.lastUsed = ++uses_;
    return storedFrame(entry.block, entry.size, entry.live);
}

bool PathTracer::find(std::uint64_t identity, Result* result) {
    const std::lock_guard<std::mutex> lock(mutex_);
    const auto found = entryOf(identity);
    if (found == entries_.end()) {
        return false;
    }
    *result = {found->error.isEmpty() ? frameOf(*found) : nullptr, found->error, true};
    return result->frame || !result->error.isEmpty();
}

PathTracer::Result PathTracer::render(Job job) {
    const std::uint64_t identity = job.identity;
    std::unique_lock<std::mutex> lock(mutex_);
    tasks_.push_front({std::move(job), nullptr});
    changed_.notify_all();
    Result result;
    changed_.wait(lock, [&] {
        const auto found = entryOf(identity);
        if (found == entries_.end()) {
            return closing_.load();
        }
        result = {found->error.isEmpty() ? frameOf(*found) : nullptr, found->error, true};
        return result.frame || !result.error.isEmpty();
    });
    return result;
}

PathTracer::Result PathTracer::start(Job job, std::function<void()> ready) {
    const std::uint64_t node = job.node;
    const std::lock_guard<std::mutex> lock(mutex_);
    // Only the newest wish of a node counts.
    tasks_.erase(std::remove_if(tasks_.begin(), tasks_.end(), [node](const Task& task) { return task.ready && task.job.node == node; }), tasks_.end());
    if (current_ != job.identity) {
        tasks_.push_back({std::move(job), std::move(ready)});
        changed_.notify_all();
    }
    const auto newest = std::find_if(newest_.begin(), newest_.end(), [node](const Newest& each) { return each.node == node; });
    return {newest != newest_.end() ? newest->frame : nullptr, {}, false};
}

void PathTracer::show(std::uint64_t node, Frame frame) {
    auto newest = std::find_if(newest_.begin(), newest_.end(), [node](const Newest& each) { return each.node == node; });
    if (newest == newest_.end()) {
        if (newest_.size() >= MostNewest) {
            newest_.erase(std::min_element(newest_.begin(), newest_.end(), [](const Newest& a, const Newest& b) { return a.lastUsed < b.lastUsed; }));
        }
        newest = newest_.insert(newest_.end(), Newest{node, nullptr, 0});
    }
    newest->frame = std::move(frame);
    newest->lastUsed = ++uses_;
}

bool PathTracer::forgetOldest() {
    const std::lock_guard<std::mutex> lock(mutex_);
    const auto oldest = std::min_element(entries_.begin(), entries_.end(), [](const Entry& a, const Entry& b) { return a.lastUsed < b.lastUsed; });
    if (oldest == entries_.end()) {
        return false;
    }
    entries_.erase(oldest);
    return true;
}

void PathTracer::trim() {
    std::uint64_t bytes = 0;
    for (const Entry& entry : entries_) {
        bytes += entry.bytes;
    }
    const auto budget = static_cast<std::uint64_t>(static_cast<double>(tiers_->capacity()) * BudgetShare);
    while (entries_.size() > 1 && (bytes > budget || entries_.size() > MostEntries)) {
        const auto oldest = std::min_element(entries_.begin(), entries_.end(), [](const Entry& a, const Entry& b) { return a.lastUsed < b.lastUsed; });
        bytes -= oldest->bytes;
        entries_.erase(oldest);
    }
}

void PathTracer::work() {
    lowerThreadPriority(); // never against the sound or the viewer
    std::unique_lock<std::mutex> lock(mutex_);
    for (;;) {
        changed_.wait(lock, [this] { return closing_.load() || !tasks_.empty(); });
        if (closing_.load()) {
            break;
        }
        Task task = std::move(tasks_.front());
        tasks_.pop_front();
        if (const auto known = entryOf(task.job.identity); known != entries_.end()) {
            // On the drive; wait for it here, where nobody minds.
            lock.unlock();
            const TierBlock::Data data = known->error.isEmpty() ? known->block.acquire() : nullptr; // only this thread changes the list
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
        current_ = task.job.identity;
        lock.unlock();
        Frame last;
        bool replaced = false;
        Entry made = compute(task, &last, &replaced);
        lock.lock();
        current_ = 0;
        if (replaced) {
            ++statistics_.replaced;
            const std::uint64_t node = task.job.node;
            if (std::none_of(tasks_.begin(), tasks_.end(), [node](const Task& each) { return each.ready && each.job.node == node; })) {
                tasks_.push_back(std::move(task)); // it only made way for someone who waits
            }
            continue;
        }
        if (closing_.load()) {
            break;
        }
        made.lastUsed = ++uses_;
        made.live = last;
        if (last) {
            show(task.job.node, last);
            ++statistics_.finished;
        }
        entries_.push_back(std::move(made));
        trim();
        changed_.notify_all();
        if (task.ready) {
            lock.unlock();
            task.ready();
            lock.lock();
        }
    }
    newest_.clear();
    lock.unlock();
    changed_.notify_all();
    render_.reset(); // lives and dies on this thread
}

PathTracer::Entry PathTracer::compute(const Task& task, Frame* last, bool* replaced) {
    const PathJob& job = task.job.path;
    Entry made;
    made.identity = task.job.identity;
    const auto begun = std::chrono::steady_clock::now();
    if (!render_) {
        render_ = PathRender::create(context_, queue_, byGpu_, &made.error);
        const std::lock_guard<std::mutex> lock(mutex_);
        statistics_.byGpu = render_ && render_->isByGpu();
    }
    if (render_ && !render_->begin(job, &made.error)) {
        // Mostly for want of memory: once more without all that earlier pictures left there.
        qCWarning(lcPathTracer).noquote() << "A picture begins again:" << made.error;
        render_.reset();
        made.error.clear();
        render_ = PathRender::create(context_, queue_, byGpu_, &made.error);
        if (render_ && !render_->begin(job, &made.error)) {
            return made;
        }
    }
    if (!render_) {
        return made;
    }
    const auto since = [](std::chrono::steady_clock::time_point then) { return std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - then).count(); };
    const double prepared = since(begun);
    render_->refuse(refused_);
    const auto moments = static_cast<int>(job.moments.size());
    const int wanted = std::max((std::max(job.paths.samples, 1) + moments - 1) / moments, 1) * moments; // as many of each
    int next = task.ready ? moments : wanted; // samples after which there is something to see
    std::shared_ptr<const DeviceImage> image;
    bool ok = true;
    while (ok && render_->samples() < wanted && !closing_.load()) {
        if (task.ready && image) { // the first picture always comes: a node that changes faster shows something
            const std::lock_guard<std::mutex> lock(mutex_);
            *replaced = std::any_of(tasks_.begin(), tasks_.end(), [&](const Task& each) { return !each.ready || each.job.node == task.job.node; });
            if (*replaced) {
                break;
            }
        }
        ok = render_->trace(slice_ > 0.0 ? slice_.load() : DriverGuard::instance().careful(task.ready ? ShortSlice : LongSlice, LeastSlice), next, &made.error);
        if (ok && render_->samples() >= next && next < wanted) {
            next = std::min(next * 2, wanted);
            ok = render_->show(job.precision, &image, &made.error);
            if (ok) {
                {
                    const std::lock_guard<std::mutex> lock(mutex_);
                    show(task.job.node, describe(image));
                }
                task.ready();
            }
        }
    }
    const double traced = since(begun) - prepared;
    if (ok && !*replaced && !closing_.load() && render_->show(job.precision, &image, &made.error)) {
        // In memory as 32 bit, whatever the GPU keeps: every reader of frames takes that.
        std::shared_ptr<const DeviceImage> precise = image;
        std::shared_ptr<FrameBufferBlock> block;
        if (image->bitsPerChannel() == 32 || render_->show(Render3DOptions::Precision::Float, &precise, &made.error)) {
            // Older pictures make room; without any the picture is there all the same, just not kept.
            do {
                made.error.clear();
                block = memory_ ? readback_.read(*precise, *memory_, &made.error) : nullptr;
                if (!block) {
                    made.error.clear();
                    own_ = own_ ? own_ : std::make_shared<VulkanHostFramePool>(context_);
                    block = readback_.read(*precise, *own_, &made.error);
                }
            } while (!block && forgetOldest());
        }
        made.error.clear();
        if (block) {
            made.size = image->size();
            made.bytes = static_cast<std::size_t>(made.size.width()) * static_cast<std::size_t>(made.size.height()) * 16;
            made.block = tiers_->put(std::move(block), made.bytes, memory_ ? memory_ : own_);
        }
        *last = made.error.isEmpty() ? describe(image) : nullptr;
        const std::lock_guard<std::mutex> lock(mutex_);
        statistics_.milliseconds = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - begun).count();
    }
    render_->end();
    qCDebug(lcPathTracer, "%d x %d, %d samples at %d moments, %zu volumes: %.0f ms to prepare, %.0f ms traced, %.0f ms to read", job.moments.front().width,
            job.moments.front().height, wanted, moments, job.matter ? job.matter->volumes.size() : 0, prepared, traced, since(begun) - prepared - traced);
    return made;
}
