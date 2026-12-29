#include "ParticlePager.h"

#include <QElapsedTimer>
#include <QObject>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <deque>
#include <future>
#include <thread>

namespace {

constexpr VkDeviceSize ChunkBytes = ParticleChunk::Bytes;
constexpr VkDeviceSize WaysBytes = static_cast<VkDeviceSize>(ParticleChunk::Particles) * 32;
constexpr VkBufferUsageFlags WordUsage = VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
constexpr int Ahead = 6; // chunks asked for before they are needed
constexpr std::uint64_t LaneShare = 4; // of the free GPU memory the lanes take this part at most

std::uint32_t lowOf(std::int32_t chunk) { return static_cast<std::uint32_t>(chunk) << ParticleChunk::Shift; }

} // namespace

struct ParticlePager::Lane {
    explicit Lane(SceneGpu& gpu) : descriptors(gpu) {}
    GpuBuffer words;   // one chunk; a wide lane: of a parent, then of children
    GpuBuffer ways;    // wide: of the chunk in the first room
    GpuBuffer offsets; // wide: of the children of its particles
    GpuBuffer number;  // wide: how many those are, for the CPU
    bool wide = false;
    VkCommandBuffer up = VK_NULL_HANDLE;
    VkCommandBuffer compute = VK_NULL_HANDLE;
    VkCommandBuffer down = VK_NULL_HANDLE;
    VkSemaphore arrived = VK_NULL_HANDLE;
    VkSemaphore computed = VK_NULL_HANDLE;
    VkFence fence = VK_NULL_HANDLE;
    bool pending = false;
    SceneDescriptors descriptors;
    ParticleSolver::Bound bound; // of the frame under way
    Whitewater::Bound foam;
    std::vector<ParticleSolver::Injecting> injections; // wide
    std::vector<Page> pages;

    // Of a chunk that lies in room `space`.
    static ParticleSolver::Window windowOf(std::int32_t chunk, std::int32_t capacity, int space = 0) {
        const std::uint32_t low = lowOf(chunk);
        const auto high = static_cast<std::uint32_t>(std::min<std::int64_t>(static_cast<std::int64_t>(low) + ParticleChunk::Particles, capacity));
        const std::uint32_t before = static_cast<std::uint32_t>(chunk) * static_cast<std::uint32_t>(ParticleChunk::Words);
        return {static_cast<std::uint32_t>(space) * static_cast<std::uint32_t>(ParticleChunk::Words) - before, low, high, 0U - low * 2U};
    }
};

ParticlePager::ParticlePager(SceneGpu& gpu, ParticleSolver& solver, VulkanContext::Queue queue) : gpu_(gpu), solver_(solver), queue_(queue) {}
ParticlePager::~ParticlePager() {
    release();
    if (compute_) vkDestroyCommandPool(gpu_.device(), compute_, nullptr);
    if (transfer_) vkDestroyCommandPool(gpu_.device(), transfer_, nullptr);
}
void ParticlePager::release() {
    dropLanes(0);
    statistics_.deviceBytes = 0;
}
void ParticlePager::dropLanes(std::size_t from) {
    QString ignored;
    finishAll(&ignored);
    for (std::size_t i = from; i < lanes_.size(); ++i) {
        const std::unique_ptr<Lane>& lane = lanes_[i];
        for (GpuBuffer* buffer : {&lane->words, &lane->ways, &lane->offsets, &lane->number}) {
            gpu_.destroy(*buffer);
        }
        const VkCommandBuffer transfers[2] = {lane->up, lane->down};
        if (lane->up) vkFreeCommandBuffers(gpu_.device(), transfer_, 2, transfers);
        if (lane->compute) vkFreeCommandBuffers(gpu_.device(), compute_, 1, &lane->compute);
        if (lane->arrived) vkDestroySemaphore(gpu_.device(), lane->arrived, nullptr);
        if (lane->computed) vkDestroySemaphore(gpu_.device(), lane->computed, nullptr);
        if (lane->fence) vkDestroyFence(gpu_.device(), lane->fence, nullptr);
    }
    lanes_.erase(lanes_.begin() + static_cast<std::ptrdiff_t>(from), lanes_.end());
}

void ParticlePager::setBudget(const Budget& budget) {
    release();
    budget_ = budget;
    memory_.reset();
    pool_.reset();
    statistics_ = {};
}
void ParticlePager::prepareMemory() {
    if (!memory_) {
        memory_ = budget_.memory ? budget_.memory : MemoryTierManager::shared();
        pool_ = std::make_shared<VulkanHostFramePool>(gpu_.sharedContext());
    }
    // What the lanes hold and what is being read is beside what the manager counts.
    pool_->setBudget(memory_->hostBudget() + 4 * DefaultLanes * ChunkBytes);
}
std::shared_ptr<ParticleStore> ParticlePager::create(const std::vector<std::int32_t>& capacities) {
    prepareMemory();
    return std::make_shared<ParticleStore>(memory_, pool_, capacities);
}

bool ParticlePager::ensure(std::size_t count, bool wide, QString* error) {
    const std::uint64_t each = ChunkBytes;
    if (budget_.deviceBytes > 0) {
        const std::uint64_t extra = wide ? ChunkBytes + WaysBytes + ParticleSolver::offsetsBytes(ParticleChunk::Particles) : 0;
        if (budget_.deviceBytes < each + extra) {
            *error = QObject::tr("The simulation needs at least %1 MB on the GPU.").arg((each + extra) >> 20);
            return false;
        }
        count = std::clamp<std::size_t>(static_cast<std::size_t>((budget_.deviceBytes - extra) / each), 1, 8);
    } else {
        const std::uint64_t room = (gpu_.context().availableDeviceMemory() + statistics_.deviceBytes) / LaneShare;
        count = std::clamp<std::size_t>(static_cast<std::size_t>(room / each), 1, count);
        if (lanes_.size() > count) { // others need it now
            release();
        }
    }
    const VkDevice device = gpu_.device();
    const auto pool = [&](std::uint32_t family, VkCommandPool* out) {
        VkCommandPoolCreateInfo info{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
        info.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
        info.queueFamilyIndex = family;
        return *out || SceneGpu::check(vkCreateCommandPool(device, &info, nullptr, out), "vkCreateCommandPool", error);
    };
    if (!pool(gpu_.context().queueFamily(), &compute_) || !pool(gpu_.context().transferFamily(), &transfer_)) {
        return false;
    }
    while (lanes_.size() < count) {
        auto lane = std::make_unique<Lane>(gpu_);
        VkCommandBufferAllocateInfo commands{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
        commands.commandPool = compute_;
        commands.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
        commands.commandBufferCount = 1;
        VkCommandBuffer transfers[2] = {};
        VkCommandBufferAllocateInfo others = commands;
        others.commandPool = transfer_;
        others.commandBufferCount = 2;
        const VkSemaphoreCreateInfo semaphore{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
        const VkFenceCreateInfo fence{VK_STRUCTURE_TYPE_FENCE_CREATE_INFO};
        const bool ok = SceneGpu::check(vkAllocateCommandBuffers(device, &commands, &lane->compute), "vkAllocateCommandBuffers", error) &&
                        SceneGpu::check(vkAllocateCommandBuffers(device, &others, transfers), "vkAllocateCommandBuffers", error) &&
                        SceneGpu::check(vkCreateSemaphore(device, &semaphore, nullptr, &lane->arrived), "vkCreateSemaphore", error) &&
                        SceneGpu::check(vkCreateSemaphore(device, &semaphore, nullptr, &lane->computed), "vkCreateSemaphore", error) &&
                        SceneGpu::check(vkCreateFence(device, &fence, nullptr, &lane->fence), "vkCreateFence", error);
        lane->up = transfers[0];
        lane->down = transfers[1];
        lanes_.push_back(std::move(lane));
        if (!ok) {
            release();
            return false;
        }
    }
    for (std::size_t i = 0; i < lanes_.size(); ++i) {
        Lane& lane = *lanes_[i];
        const bool needsWide = wide && i == 0; // spawns take the first lane
        const VkDeviceSize bytes = ChunkBytes * (needsWide ? 2 : 1);
        if (lane.words.size < bytes) {
            gpu_.destroy(lane.words); // idle
            if (!gpu_.createSharedBuffer(bytes, WordUsage, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &lane.words, error)) {
                if (i == 0) {
                    return false;
                }
                error->clear(); // fewer lanes are slower, no more
                dropLanes(i);
                break;
            }
        }
        if (needsWide && !lane.number.buffer &&
            (!gpu_.createBuffer(WaysBytes, VK_BUFFER_USAGE_STORAGE_BUFFER_BIT, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &lane.ways, error) ||
             !gpu_.createBuffer(ParticleSolver::offsetsBytes(ParticleChunk::Particles), VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT,
                                VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, &lane.offsets, error) ||
             !gpu_.createBuffer(8, VK_BUFFER_USAGE_TRANSFER_DST_BIT, SceneGpu::HostMemory, &lane.number, error))) {
            return false;
        }
        lane.wide = lane.number.buffer != VK_NULL_HANDLE;
    }
    statistics_.deviceBytes = 0;
    for (const std::unique_ptr<Lane>& lane : lanes_) {
        statistics_.deviceBytes += lane->words.size + lane->ways.size + lane->offsets.size;
    }
    return true;
}

ParticlePager::Lane* ParticlePager::next(QString* error) {
    Lane& lane = *lanes_[turn_++ % lanes_.size()];
    return finish(lane, error) ? &lane : nullptr;
}

TierBlock::Data ParticlePager::hostBlock(std::size_t bytes, QString* error) {
    for (int tries = 0; tries < 200; ++tries) {
        if (std::shared_ptr<FrameBufferBlock> block = pool_->allocate(bytes)) {
            return block;
        }
        if (!memory_->waitForRoom(bytes)) {
            break;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    *error = QObject::tr("The simulation does not fit into the memory and the scratch drive (Preferences, Playback).");
    return nullptr;
}
// The chunk in memory the GPU reads.
TierBlock::Data ParticlePager::load(const TierBlock& chunk, std::size_t bytes, QString* error) {
    QElapsedTimer timer;
    timer.start();
    const TierBlock::Data data = chunk.acquire();
    statistics_.waited += static_cast<double>(timer.nsecsElapsed()) / 1e9;
    if (!data) {
        *error = QObject::tr("A part of the simulation could not be read back from the scratch drive.");
        return nullptr;
    }
    if (pool_->bufferFor(data.get())) {
        return data;
    }
    const TierBlock::Data copy = hostBlock(bytes, error);
    if (copy) {
        std::memcpy(copy->data, data->data, bytes);
    }
    return copy;
}

bool ParticlePager::start(Lane& lane, std::vector<Page> pages, const Record& record, QString* error) {
    if (!finish(lane, error)) {
        return false;
    }
    std::vector<bool> loads(pages.size(), false);
    bool up = false;
    bool down = false;
    for (std::size_t i = 0; i < pages.size(); ++i) {
        Page& page = pages[i];
        if (page.data) {
            loads[i] = up = true;
            if (!pool_->flush(page.data.get(), error)) {
                return false;
            }
            continue;
        }
        const std::size_t bytes = page.bytes = ParticleStore::bytesOf(store_->capacities_[page.system]);
        TierBlock& chunk = store_->chunks_[page.system][static_cast<std::size_t>(page.chunk)];
        loads[i] = static_cast<bool>(chunk);
        up = up || loads[i];
        down = down || page.saves;
        if (loads[i] || page.saves) {
            page.data = loads[i] ? load(chunk, bytes, error) : hostBlock(bytes, error);
            if (!page.data || !pool_->flush(page.data.get(), error)) {
                return false;
            }
        }
        if (page.saves) {
            chunk.reset(); // what comes back lies in the same place
        }
    }
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    const auto submit = [&](VulkanContext::Queue queue, VkCommandBuffer command, VkSemaphore wait, VkSemaphore signal, VkFence fence) {
        constexpr VkPipelineStageFlags Stages = VK_PIPELINE_STAGE_TRANSFER_BIT;
        constexpr VkPipelineStageFlags Computes = VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_TRANSFER_BIT;
        VkSubmitInfo info{VK_STRUCTURE_TYPE_SUBMIT_INFO};
        info.commandBufferCount = 1;
        info.pCommandBuffers = &command;
        info.waitSemaphoreCount = wait ? 1 : 0;
        info.pWaitSemaphores = &wait;
        info.pWaitDstStageMask = command == lane.compute ? &Computes : &Stages;
        info.signalSemaphoreCount = signal ? 1 : 0;
        info.pSignalSemaphores = &signal;
        return SceneGpu::check(vkEndCommandBuffer(command), "vkEndCommandBuffer", error) &&
               SceneGpu::check(gpu_.context().submit(queue, info, fence), "vkQueueSubmit", error);
    };
    // The compute commands first: if they cannot be recorded nothing was submitted.
    vkResetCommandBuffer(lane.compute, 0);
    if (!SceneGpu::check(vkBeginCommandBuffer(lane.compute, &begin), "vkBeginCommandBuffer", error)) {
        return false;
    }
    ComputePrograms::barrier(lane.compute); // the lanes before
    for (std::size_t i = 0; i < pages.size(); ++i) {
        if (!loads[i]) {
            vkCmdFillBuffer(lane.compute, lane.words.buffer, static_cast<VkDeviceSize>(pages[i].space) * ChunkBytes,
                            pages[i].bytes, 0);
        }
    }
    ComputePrograms::barrier(lane.compute);
    if (!record({lane.compute, &lane.descriptors, number_, blank_}, lane, error)) {
        return false;
    }
    ComputePrograms::barrier(lane.compute);
    if (up) {
        vkResetCommandBuffer(lane.up, 0);
        if (!SceneGpu::check(vkBeginCommandBuffer(lane.up, &begin), "vkBeginCommandBuffer", error)) {
            return false;
        }
        for (std::size_t i = 0; i < pages.size(); ++i) {
            if (loads[i]) {
                const VkBufferCopy all{0, static_cast<VkDeviceSize>(pages[i].space) * ChunkBytes, pages[i].bytes};
                vkCmdCopyBuffer(lane.up, pool_->bufferFor(pages[i].data.get()), lane.words.buffer, 1, &all);
                statistics_.moved += all.size;
            }
        }
        if (!submit(VulkanContext::Queue::Transfer, lane.up, VK_NULL_HANDLE, lane.arrived, VK_NULL_HANDLE)) {
            return false;
        }
    }
    vkResetFences(gpu_.device(), 1, &lane.fence);
    if (!submit(queue_, lane.compute, up ? lane.arrived : VK_NULL_HANDLE, down ? lane.computed : VK_NULL_HANDLE, down ? VK_NULL_HANDLE : lane.fence)) {
        return false;
    }
    if (down) {
        vkResetCommandBuffer(lane.down, 0);
        if (!SceneGpu::check(vkBeginCommandBuffer(lane.down, &begin), "vkBeginCommandBuffer", error)) {
            return false;
        }
        for (const Page& page : pages) {
            if (page.saves) {
                const VkBufferCopy all{static_cast<VkDeviceSize>(page.space) * ChunkBytes, 0, page.bytes};
                vkCmdCopyBuffer(lane.down, lane.words.buffer, pool_->bufferFor(page.data.get()), 1, &all);
                statistics_.moved += all.size;
            }
        }
        VkMemoryBarrier toHost{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        toHost.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        toHost.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
        vkCmdPipelineBarrier(lane.down, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &toHost, 0, nullptr, 0, nullptr);
        if (!submit(VulkanContext::Queue::Transfer, lane.down, lane.computed, VK_NULL_HANDLE, lane.fence)) {
            return false;
        }
    }
    lane.pending = true;
    lane.pages = std::move(pages);
    statistics_.chunks += lane.pages.size();
    return true;
}

bool ParticlePager::finish(Lane& lane, QString* error) {
    if (!lane.pending) {
        return true;
    }
    lane.pending = false;
    bool ok = SceneGpu::check(gpu_.context().wait(lane.fence), "vkWaitForFences", error);
    for (Page& page : lane.pages) {
        if (!page.saves || !ok) {
            continue;
        }
        const std::size_t bytes = page.bytes;
        QElapsedTimer timer;
        timer.start();
        ok = pool_->invalidate(page.data.get(), error);
        if (ok && !memory_->waitForRoom(bytes)) {
            *error = QObject::tr("The simulation does not fit into the memory and the scratch drive (Preferences, Playback).");
            ok = false;
        }
        statistics_.waited += static_cast<double>(timer.nsecsElapsed()) / 1e9;
        TierBlock& chunk = store_->chunks_[page.system][static_cast<std::size_t>(page.chunk)];
        chunk = memory_->put(std::move(page.data), bytes, pool_);
        if (ok && !chunk) {
            *error = QObject::tr("The simulation has too many parts for the memory of this computer.");
            ok = false;
        }
    }
    lane.pages.clear();
    return ok;
}
bool ParticlePager::finishAll(QString* error) {
    bool ok = true;
    for (std::size_t i = 0; i < lanes_.size(); ++i) {
        ok = finish(*lanes_[(turn_ + i) % lanes_.size()], error) && ok;
    }
    return ok;
}

// --- a frame ------------------------------------------------------------------------

bool ParticlePager::visit(const ParticlePages& pages, const std::vector<ParticleSystem>& systems, const std::vector<bool>& wanted, VkImageView blank,
                          std::uint64_t number, const Visit& visit, QString* error) {
    prepareMemory();
    if (!ensure(DefaultLanes, false, error)) {
        return false;
    }
    // Of a store the GPU takes the chunks from where they lie. Those of a file are read
    // and unpacked side by side.
    const auto* store = dynamic_cast<const ParticleStore*>(&pages);
    store_ = const_cast<ParticleStore*>(store); // nothing is saved into it
    blank_ = blank;
    number_ = number;
    struct Item {
        std::size_t system;
        std::int32_t chunk;
        std::size_t block;
    };
    std::vector<Item> items;
    std::size_t block = 0;
    for (std::size_t i = 0; i < systems.size(); ++i) {
        for (std::int32_t c = 0; c < ParticleChunk::countOf(systems[i].used()); ++c, ++block) {
            if (wanted[i] && (!store || store->chunks_[i][static_cast<std::size_t>(c)])) {
                items.push_back({i, c, block});
            }
        }
    }
    struct Read {
        TierBlock::Data data;
        QString error;
    };
    const auto readBlock = [&](const Item& item) {
        Read out;
        const ParticleBlock from = pages.read(item.block, &out.error);
        const std::int32_t capacity = systems[item.system].capacity;
        if (!from.words || !(out.data = hostBlock(ParticleStore::bytesOf(capacity), &out.error))) {
            out.data = nullptr;
            return out;
        }
        auto* words = reinterpret_cast<std::uint32_t*>(out.data->data);
        for (int s = 0; s < ParticleChunk::Streams; ++s) {
            std::copy_n(from.stream(s), from.count, words + static_cast<std::ptrdiff_t>(s) * ParticleChunk::spanOf(capacity));
        }
        return out;
    };
    std::deque<std::future<Read>> reads; // gone before what they use
    bool ok = true;
    for (std::size_t n = 0; ok && n < items.size(); ++n) {
        const Item& item = items[n];
        const std::int32_t capacity = systems[item.system].capacity;
        Page page{item.system, item.chunk, false, 0, ParticleStore::bytesOf(capacity), nullptr};
        if (store) {
            for (std::size_t a = n + 1; a < std::min(n + 1 + Ahead, items.size()) && memory_->fits(static_cast<std::uint64_t>(Ahead) * ChunkBytes); ++a) {
                store->chunks_[items[a].system][static_cast<std::size_t>(items[a].chunk)].prefetch();
            }
        } else {
            for (std::size_t a = n + reads.size(); a < std::min(n + Ahead, items.size()); ++a) {
                reads.push_back(std::async(std::launch::async, readBlock, items[a]));
            }
            Read read = reads.front().get();
            reads.pop_front();
            page.data = std::move(read.data);
            if (!page.data) {
                *error = read.error;
                ok = false;
                break;
            }
        }
        Lane* lane = next(error);
        if (!lane) {
            ok = false;
            break;
        }
        lane->descriptors.reset();
        const ParticleSolver::Window window = Lane::windowOf(item.chunk, capacity);
        ok = start(*lane, {std::move(page)}, [&](const ComputeRecording& to, Lane& at, QString* why) {
            const std::uint32_t end = std::min(window.high, static_cast<std::uint32_t>(systems[item.system].used()));
            return visit(to, at.words.buffer, item.system, window, window.low, end - window.low, why);
        }, error);
    }
    ok = finishAll(error) && ok;
    return ok;
}

bool ParticlePager::advance(const Frame& frame, std::vector<ParticleSystem>* systems, ParticleStore* store, QString* error) {
    prepareMemory();
    const SimulationStep& step = frame.step;
    const std::size_t count = systems->size();
    const auto partCount = static_cast<std::size_t>(frame.parts);
    const auto traced = [&](std::size_t i) { return step.systems[i].traced; };
    const std::size_t foam = frame.whitewater ? static_cast<std::size_t>(step.liquid.whitewater) : count; // the system of the whitewater, if there is one
    const bool wide = foam < count || std::any_of(step.systems.begin(), step.systems.end(), [](const SimulationStep::System& s) { return s.traced; });
    if (!ensure(DefaultLanes, wide, error)) {
        return false;
    }
    store_ = store;
    blank_ = frame.blank;
    number_ = frame.number;
    // What is born when, and how many there are then.
    std::vector<ParticleSolver::Moment> moments;
    std::vector<std::vector<std::int32_t>> used(partCount + 1, std::vector<std::int32_t>(count));
    for (std::size_t part = 0; part <= partCount; ++part) {
        for (std::size_t i = 0; i < count; ++i) {
            used[part][i] = (*systems)[i].used();
        }
        if (part < partCount) {
            moments.push_back(ParticleSolver::next(step, frame.seconds, frame.length, static_cast<int>(part), frame.parts, systems));
        }
    }
    store->used_ = used.back();
    std::vector<ParticleSolver::Injecting> injections;
    for (std::size_t v = 0; v < step.volumes.size(); ++v) {
        for (const SimulationStep::Injection& injection : step.volumes[v].injections) {
            injections.push_back({&injection, &frame.volumes[v], injections.size(), VK_NULL_HANDLE});
        }
    }
    const bool injects = !injections.empty();
    for (const std::unique_ptr<Lane>& lane : lanes_) {
        lane->descriptors.reset();
        lane->bound = {};
        lane->foam = {};
        lane->injections.clear();
    }
    const auto bound = [&](const ComputeRecording& to, Lane& lane, QString* why) {
        if (lane.bound.step) {
            return true;
        }
        ParticleSolver::Memory memory;
        memory.words = lane.words.buffer;
        memory.born = frame.born;
        memory.volumes = &frame.volumes;
        memory.ways = lane.ways.buffer;
        memory.offsets.assign(count, lane.offsets.buffer ? ComputeBinding::of(lane.offsets) : ComputeBinding::of(frame.born));
        if (!solver_.bind(to, step, frame.tables, frame.pictures, memory, &lane.bound, why)) {
            return false;
        }
        if (frame.whitewater && !frame.whitewater->bind(to, step, frame.tables, *frame.liquid, lane.words.buffer, frame.born, &lane.foam, why)) {
            return false;
        }
        lane.injections = lane.wide ? injections : std::vector<ParticleSolver::Injecting>();
        for (ParticleSolver::Injecting& injecting : lane.injections) {
            if (!frame.bricks.begin(to, *injecting.volume, why) ||
                !solver_.bindInjection(to, lane.words.buffer, lane.ways.buffer, frame.bricks.marks(), &injecting, why)) {
                return false;
            }
        }
        return true;
    };
    const auto capacityOf = [&](std::size_t i) { return step.systems[i].capacity; };
    const auto spawned = [&](std::size_t i) { return step.systems[i].parent >= 0 || i == foam; }; // how many there are, only the GPU knows
    const auto foamAt = [&](std::size_t part) {
        return Whitewater::Moment{frame.simulated * frame.parts + static_cast<std::int32_t>(part), static_cast<float>(frame.length / frame.parts)};
    };
    const auto drive = [&](VkCommandBuffer command, Lane& lane, const ParticleSolver::Window& window, std::size_t part) {
        frame.whitewater->drive(command, lane.foam, foamAt(part), {window.base, static_cast<std::int32_t>(window.low >> ParticleChunk::Shift)});
        ComputePrograms::barrier(command);
    };
    const bool crowds = ParticleSolver::hasCrowds(step); // look at the velocities before anything moves
    // `part` on: births and the way of a chunk.
    const auto live = [&](VkCommandBuffer command, Lane& lane, std::size_t i, const ParticleSolver::Window& window, std::size_t part) {
        if (i == foam && !crowds) {
            drive(command, lane, window, part);
        }
        solver_.emitNew(command, lane.bound, moments[part], i, window);
        ComputePrograms::barrier(command);
        const std::uint32_t end = std::min(window.high, static_cast<std::uint32_t>(used[part + 1][i]));
        if (end > window.low) {
            solver_.move(command, lane.bound, moments[part], i, window, window.low, end - window.low);
        }
        ComputePrograms::barrier(command);
    };
    // All chunks of a system through the lanes. `backwards` where the last sweep ended:
    // what it left in RAM is used first.
    const auto sweep = [&](std::size_t i, std::int32_t particles, bool saves, bool newOnes, bool backwards,
                           const std::function<void(VkCommandBuffer, Lane&, const ParticleSolver::Window&)>& record) {
        const std::int32_t chunks = ParticleChunk::countOf(particles);
        for (std::int32_t n = 0; n < chunks; ++n) {
            const auto at = [&](std::int32_t k) -> const TierBlock& { return store->chunks_[i][static_cast<std::size_t>(backwards ? chunks - 1 - k : k)]; };
            for (std::int32_t a = n + 1; a <= std::min(n + Ahead, chunks - 1) && memory_->fits(static_cast<std::uint64_t>(Ahead) * ChunkBytes); ++a) {
                at(a).prefetch();
            }
            if (!newOnes && !at(n)) {
                continue; // nobody there
            }
            const std::int32_t c = backwards ? chunks - 1 - n : n;
            Lane* lane = next(error);
            if (!lane || !start(*lane, {{i, c, saves, 0, 0, nullptr}}, [&](const ComputeRecording& to, Lane& on, QString* why) {
                    if (!bound(to, on, why)) {
                        return false;
                    }
                    record(to.command, on, Lane::windowOf(c, capacityOf(i)));
                    return true;
                }, error)) {
                return false;
            }
        }
        return true;
    };

    // Those that need nobody else: a chunk goes through the whole frame at once.
    std::vector<bool> alone(count);
    bool others = false;
    for (std::size_t i = 0; i < count; ++i) {
        const SimulationStep::System& s = step.systems[i];
        alone[i] = !spawned(i) && !s.traced && !s.crowded && !(s.flows && injects && partCount > 1);
        others = others || !alone[i];
    }
    const bool backwards = store->lastUp_;
    for (std::size_t n = 0; n < count; ++n) {
        const std::size_t i = backwards ? count - 1 - n : n;
        if (alone[i] && !sweep(i, used.back()[i], true, true, backwards, [&](VkCommandBuffer command, Lane& lane, const ParticleSolver::Window& window) {
                for (std::size_t part = 0; part < partCount; ++part) {
                    live(command, lane, i, window, part);
                }
            })) {
            finishAll(error);
            return false;
        }
    }
    store->lastUp_ = !backwards;
    if (!finishAll(error)) {
        return false;
    }
    if (!others) {
        return true;
    }

    // The others part by part, children after their parents.
    const auto plain = [&](const std::function<void(VkCommandBuffer, Lane&)>& record) { // no chunk
        return start(*lanes_[0], {}, [&](const ComputeRecording& to, Lane& lane, QString* why) {
            if (!bound(to, lane, why)) {
                return false;
            }
            record(to.command, lane);
            return true;
        }, error) && finish(*lanes_[0], error);
    };
    const std::vector<int> levels = ParticleSolver::levelsOf(step);
    const int deepest = *std::max_element(levels.begin(), levels.end());
    const auto toHost = [](VkCommandBuffer command, VkBuffer numbers, const Lane& on) {
        const VkBufferCopy both{0, 0, 8};
        vkCmdCopyBuffer(command, numbers, on.number.buffer, 1, &both);
        VkMemoryBarrier seen{VK_STRUCTURE_TYPE_MEMORY_BARRIER};
        seen.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        seen.dstAccessMask = VK_ACCESS_HOST_READ_BIT;
        vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_HOST_BIT, 0, 1, &seen, 0, nullptr, 0, nullptr);
    };
    // The chunks of `system` that those just counted go into, one after the other in room
    // `space` of the first lane.
    const auto settle = [&](std::size_t system, int space, const std::function<void(VkCommandBuffer, Lane&, std::int32_t, const ParticleSolver::Window&)>& record) {
        Lane& lane = *lanes_[0];
        std::uint32_t numbers[2];
        std::memcpy(numbers, lane.number.mapped, sizeof numbers);
        const auto capacity = static_cast<std::uint32_t>(capacityOf(system));
        const std::uint32_t kept = std::min(numbers[0], capacity);
        const std::uint32_t first = numbers[1] + (numbers[0] - kept);
        std::vector<bool> touched(static_cast<std::size_t>(ParticleChunk::countOf(capacityOf(system))), false);
        for (std::uint32_t done = 0; done < kept;) { // chunk by chunk of their places
            const std::uint32_t place = (first + done) % capacity;
            touched[place >> ParticleChunk::Shift] = true;
            done += std::min(lowOf(static_cast<std::int32_t>(place >> ParticleChunk::Shift) + 1), capacity) - place;
        }
        for (std::size_t t = 0; t < touched.size(); ++t) {
            const auto chunk = static_cast<std::int32_t>(t);
            if (touched[t] && !start(lane, {{system, chunk, true, space, 0, nullptr}}, [&](const ComputeRecording& to, Lane& on, QString*) {
                    record(to.command, on, chunk, Lane::windowOf(chunk, capacityOf(system), space));
                    return true;
                }, error)) {
                return false;
            }
        }
        return finish(lane, error);
    };
    // The children the particles of chunk `c` of `parent` have, which lies in the first lane.
    const auto spawn = [&](std::size_t child, std::int32_t c, std::uint32_t parents, std::size_t parent, std::size_t part) {
        const ParticleSolver::Window from = Lane::windowOf(c, capacityOf(parent));
        return plain([&](VkCommandBuffer command, Lane& on) {
                solver_.count(command, on.bound, moments[part], child, from, from.low, parents);
                ComputePrograms::barrier(command);
                solver_.sum(command, on.bound, moments[part], child, parents);
                ComputePrograms::barrier(command);
                toHost(command, on.offsets.buffer, on);
            }) &&
            settle(child, 1, [&](VkCommandBuffer command, Lane& on, std::int32_t, const ParticleSolver::Window& to) {
                solver_.place(command, on.bound, moments[part], child, to, from, from.low, parents);
            });
    };
    // What the liquid gives off in a part of the step.
    const auto foams = [&](std::size_t part) {
        const Whitewater::Moment now = foamAt(part);
        return plain([&](VkCommandBuffer command, Lane& on) {
                frame.whitewater->count(command, on.foam, now);
                ComputePrograms::barrier(command);
                toHost(command, frame.whitewater->numbers(), on);
            }) &&
            settle(foam, 0, [&](VkCommandBuffer command, Lane& on, std::int32_t chunk, const ParticleSolver::Window& to) {
                frame.whitewater->place(command, on.foam, now, {to.base, chunk});
            }) &&
            (!crowds || (sweep(foam, capacityOf(foam), true, false, false, [&](VkCommandBuffer command, Lane& lane, const ParticleSolver::Window& window) { drive(command, lane, window, part); }) &&
                         finishAll(error)));
    };
    // A chunk of particles whose way others need stays until those are done.
    const auto follow = [&](std::size_t i, std::size_t part) {
        const std::int32_t particles = used[part + 1][i];
        for (std::int32_t c = 0; c < ParticleChunk::countOf(particles); ++c) {
            if (spawned(i) && !store->chunks_[i][static_cast<std::size_t>(c)]) {
                continue;
            }
            const ParticleSolver::Window window = Lane::windowOf(c, capacityOf(i));
            const std::uint32_t here = std::min(window.high, static_cast<std::uint32_t>(particles)) - window.low;
            if (!start(*lanes_[0], {{i, c, true, 0, 0, nullptr}}, [&](const ComputeRecording& to, Lane& lane, QString* why) {
                    if (!bound(to, lane, why)) {
                        return false;
                    }
                    live(to.command, lane, i, window, part);
                    for (const ParticleSolver::Injecting& injecting : lane.injections) {
                        if (static_cast<std::size_t>(injecting.injection->system) != i) {
                            continue;
                        }
                        // Every chunk brings its bricks.
                        if (!frame.bricks.begin(to, *injecting.volume, why)) {
                            return false;
                        }
                        solver_.mark(to.command, injecting, moments[part].dt, window, capacityOf(i), window.low, here);
                        if (!frame.bricks.update(to, *injecting.volume, false, why)) {
                            return false;
                        }
                        solver_.splat(to.command, injecting, moments[part].dt, window, capacityOf(i), window.low, here);
                        ComputePrograms::barrier(to.command);
                    }
                    return true;
                }, error)) {
                return false;
            }
            for (std::size_t child = 0; child < count; ++child) {
                if (step.systems[child].parent == static_cast<std::int32_t>(i) && !spawn(child, c, here, i, part)) {
                    return false;
                }
            }
        }
        return finish(*lanes_[0], error);
    };
    const auto run = [&] {
        for (std::size_t part = 0; part < partCount; ++part) {
            if (foam < count && !foams(part)) {
                return false;
            }
            if (crowds) {
                if (!plain([&](VkCommandBuffer command, Lane& lane) { solver_.clearCrowds(command, lane.bound); })) {
                    return false;
                }
                for (std::size_t i = 0; i < count; ++i) {
                    if (step.systems[i].crowded && !sweep(i, used[part][i], false, false, false, [&](VkCommandBuffer command, Lane& lane, const ParticleSolver::Window& window) {
                            solver_.gather(command, lane.bound, moments[part], i, window, window.low, std::min(window.high, static_cast<std::uint32_t>(used[part][i])) - window.low);
                        })) {
                        return false;
                    }
                }
                store->lastUp_ = true;
                if (!finishAll(error)) {
                    return false;
                }
            }
            if (injects && !plain([&](VkCommandBuffer command, Lane& lane) {
                    for (const ParticleSolver::Injecting& injecting : lane.injections) {
                        solver_.clearGathered(command, injecting);
                    }
                })) {
                return false;
            }
            for (int level = 0; level <= deepest; ++level) {
                for (std::size_t i = 0; i < count; ++i) {
                    if (alone[i] || levels[i] != level) {
                        continue;
                    }
                    const bool ok = traced(i) ? follow(i, part)
                                              : sweep(i, used[part + 1][i], true, !spawned(i), store->lastUp_, [&](VkCommandBuffer command, Lane& lane, const ParticleSolver::Window& window) {
                                                    live(command, lane, i, window, part);
                                                });
                    if (!ok || !finishAll(error)) {
                        return false;
                    }
                }
                store->lastUp_ = !store->lastUp_;
            }
            if (injects && !plain([&](VkCommandBuffer command, Lane& lane) {
                    for (const ParticleSolver::Injecting& injecting : lane.injections) {
                        solver_.pour(command, injecting, moments[part].dt);
                        ComputePrograms::barrier(command);
                    }
                })) {
                return false;
            }
        }
        return true;
    };
    const bool ok = run();
    QString late;
    return finishAll(ok ? error : &late) && ok;
}
