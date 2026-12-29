#pragma once

#include "ScratchFile.h"
#include "ScratchSpace.h"
#include "backend/Concurrency/WakeSignal.h"
#include "backend/RenderCore/Frames/FrameBufferAllocator.h"

#include <QString>

#include <algorithm>
#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdint>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

class MemoryTierManager;

// A large immutable block (a decoded frame, a matte) that the manager may
// move to the scratch drive while nobody uses it. Owned by one cache;
// dropping it frees the memory and the place on the drive.
class TierBlock final {
public:
    using Data = std::shared_ptr<const FrameBufferBlock>;

    TierBlock() = default;
    ~TierBlock() { reset(); }
    TierBlock(TierBlock&& other) noexcept { swap(other); }
    TierBlock& operator=(TierBlock&& other) noexcept {
        TierBlock(std::move(other)).swap(*this);
        return *this;
    }

    // The data if it is in RAM, valid as long as the caller holds it. Null:
    // it is being loaded now; ask again. Never waits (any thread).
    Data tryAcquire() const;
    // Starts loading it if there is room, without waiting.
    void prefetch() const;
    // Waits for the drive, and for room in RAM before (worker threads only). Null: it
    // could not be read.
    Data acquire() const;

    explicit operator bool() const noexcept { return manager_ != nullptr; }
    void reset();

private:
    friend class MemoryTierManager;
    TierBlock(std::shared_ptr<MemoryTierManager> manager, int slot) : manager_(std::move(manager)), slot_(slot) {}
    void swap(TierBlock& other) noexcept {
        manager_.swap(other.manager_);
        std::swap(slot_, other.slot_);
    }

    std::shared_ptr<MemoryTierManager> manager_;
    int slot_ = -1;
};

// Host memory of the caches as one budget with the scratch drive below it:
//
//   VRAM            images of the renderers (VulkanContext::
//                   availableDeviceMemory(), CompositionPlan)
//   host RAM        blocks here, mostly GPU-readable (VulkanHostFramePool)
//   scratch drive   blocks not used for longest, once the RAM passes the
//                   high-water mark (ScratchFile)
//
// Readers never wait for a lock: the state and the readers of a block are
// one atomic word. A single thread decides what moves, compresses (zstd 1,
// only for slow drives) and starts the transfers. The budget follows the RAM
// that is free on the computer, the place on the drive what is free there.
//
// A failed transfer is repeated: a block that cannot be written stays in RAM and
// is written again somewhere else, one that cannot be read or comes back changed
// is read again; without memory to load one into, it waits. Only a drive that keeps failing is given up, and tried again
// later.
class MemoryTierManager final : public std::enable_shared_from_this<MemoryTierManager> {
public:
    static constexpr int MaximumBlocks = 16384;
    static constexpr std::uint64_t LargestChunk = std::uint64_t(64) << 20;
    static constexpr std::uint64_t SmallestChunk = std::uint64_t(2) << 20;
    static constexpr double HighWater = 0.75; // of the budget: spilling starts
    static constexpr double LowWater = 0.60;  // and ends

    struct Settings {
        double hostShare = 0.6;           // of the RAM others leave free, now
        std::uint64_t hostBytes = 0;      // instead of hostShare if > 0
        bool spill = true;
        QString scratchDirectory;         // empty = the temporary directory
        std::uint64_t scratchBytes = std::uint64_t(64) << 30;
        // Blocks are compressed for drives that write fewer bytes per second.
        double compressBelow = 3.0e9;

        bool operator==(const Settings& o) const {
            return hostShare == o.hostShare && hostBytes == o.hostBytes && spill == o.spill &&
                   scratchDirectory == o.scratchDirectory && scratchBytes == o.scratchBytes && compressBelow == o.compressBelow;
        }
    };
    struct Statistics {
        std::uint64_t residentBytes = 0;
        std::uint64_t peakBytes = 0;    // the most there ever were
        std::uint64_t written = 0;      // bytes to the drive and back
        std::uint64_t read = 0;
        std::uint64_t scratchBytes = 0; // taken on the drive
        std::uint64_t spilled = 0;      // blocks written
        std::uint64_t loaded = 0;       // blocks read back
        std::uint64_t compressed = 0;   // of the written ones
        std::uint64_t repeated = 0;     // transfers that failed and began again
        double writeSpeed = 0.0;        // bytes per second
        double readSpeed = 0.0;
    };

    // The manager all caches share; lives as long as one of them.
    static std::shared_ptr<MemoryTierManager> shared();
    // For the next manager shared() creates; the budget also for a living one.
    static void configureShared(const Settings& settings);
    static std::uint64_t freeHostMemory();

    // `drive`: instead of a scratch file of its own.
    static std::shared_ptr<MemoryTierManager> create(const Settings& settings, std::unique_ptr<ScratchFile> drive = nullptr);
    ~MemoryTierManager();
    MemoryTierManager(const MemoryTierManager&) = delete;
    MemoryTierManager& operator=(const MemoryTierManager&) = delete;

    // Hands `data` (`bytes` of it) over. A block that comes back from the
    // drive lies in memory of `allocator` if that has some left. Empty: too
    // many blocks.
    TierBlock put(TierBlock::Data data, std::size_t bytes, std::shared_ptr<FrameBufferAllocator> allocator);

    // `bytes` more keep the RAM within its budget; if not, the caller should
    // drop blocks or stop.
    bool fits(std::uint64_t bytes) const noexcept {
        return resident_.load(std::memory_order_relaxed) + bytes <= budget_.load(std::memory_order_relaxed);
    }
    // Waits until they do (worker threads only). False: nothing more can be moved to the
    // drive, or nothing moved for long.
    bool waitForRoom(std::uint64_t bytes) { return waitForRoom(bytes, 10.0, false); }
    // No more than `bytes` for the blocks until holdBack(0), whatever the settings give (an
    // export, whose pictures need the RAM).
    void holdBack(std::uint64_t bytes);
    // How large the pieces should be into which something large is cut before put(): the less
    // RAM the caches have the smaller, and half as large after each shortage; larger again
    // once there was none for a while. Never so small that the budget is more than some
    // hundred of them: a driver allows only a few thousand pieces of memory in all.
    std::uint64_t chunkBytes() const noexcept {
        const std::uint64_t least = std::clamp(hostBudget() / 512, SmallestChunk, LargestChunk);
        return std::clamp(std::min(hostBudget() / 32, LargestChunk) >> shortages_.load(std::memory_order_relaxed), least, LargestChunk) / SmallestChunk * SmallestChunk;
    }
    // There was no memory for a piece (any thread).
    void noteShortage() noexcept;
    std::uint64_t hostBudget() const noexcept { return budget_.load(std::memory_order_relaxed); }
    // Share of the budget that is taken (any thread, no lock).
    double hostLoad() const noexcept {
        const std::uint64_t budget = hostBudget();
        return budget == 0 ? 0.0
                           : static_cast<double>(resident_.load(std::memory_order_relaxed)) / static_cast<double>(budget);
    }
    // What the blocks may take in RAM and on the drive together.
    std::uint64_t capacity() const noexcept { return hostBudget() + (scratch_ ? settings_.scratchBytes : 0); }
    bool canSpill() const noexcept { return scratch_ != nullptr && !scratchFailed_.load(std::memory_order_relaxed); }
    Statistics statistics() const;

private:
    friend class TierBlock;

    enum State : std::uint32_t { Free, Claimed, Resident, Spilling, Spilled, Requested, Loading, Failed };
    // Word of a slot: state, whether its TierBlock is gone, readers.
    static constexpr std::uint32_t StateMask = 0xF;
    static constexpr std::uint32_t Dropped = 0x10;
    static constexpr std::uint32_t Reader = 0x100;
    enum Transfer : std::uint8_t { None, Succeeded, Broken };

    // Belongs to whoever brought the slot into its state.
    struct Block {
        TierBlock::Data data;
        std::shared_ptr<FrameBufferAllocator> allocator;
        std::size_t bytes = 0;
        // On the drive.
        std::uint64_t offset = 0;
        std::uint64_t stored = 0;
        std::vector<std::uint32_t> pieces; // sizes of the compressed pieces, empty = raw
        // Memory of the transfer under way.
        std::shared_ptr<FrameBufferBlock> staging;
        std::uint64_t used = 0; // lastUse_ when the spill began
        std::uint64_t sum = 0;  // of what was written
        int tries = 0;          // of reading it that failed
        int lacks = 0;          // times there was no memory for it
        std::int64_t notBefore = 0; // the next one
    };

    MemoryTierManager(const Settings& settings, std::unique_ptr<ScratchFile> drive);
    TierBlock::Data tryAcquire(int slot);
    TierBlock::Data acquire(int slot);
    bool take(std::uint64_t bytes) noexcept; // room, if there is
    // Has a block loaded that is on the drive; `counted`: its room was taken.
    void request(int slot, bool counted);
    // `takes`: the room is counted as taken with it.
    bool waitForRoom(std::uint64_t bytes, double longestStandstill, bool takes);
    void drop(int slot);

    // On the worker.
    void work();
    bool service(int slot);
    void followResources();
    void setHostBudget(const Settings& settings);
    void wakeAt(std::int64_t time) { soon_ = std::min(soon_, time); }
    void spillOldest();
    bool beginSpill(int slot);
    void endSpill(int slot, bool succeeded);
    void beginLoad(int slot);
    void endLoad(int slot, bool succeeded);
    void lackLoad(int slot);
    void freeSlot(int slot);
    void releasePlace(Block& block);
    void clock(bool writing, std::uint64_t bytes, int change);
    std::uint64_t reside(std::uint64_t bytes); // more; the sum

    static std::uint32_t stateOf(std::uint32_t word) { return word & StateMask; }

    const Settings settings_;
    std::unique_ptr<ScratchFile> scratch_;
    std::atomic<bool> scratchFailed_{false};
    std::atomic<std::uint64_t> budget_{0};
    std::atomic<double> hostShare_{0.0}; // 0: the budget is fixed
    std::atomic<std::uint64_t> heldBack_{0}; // holdBack()
    std::atomic<std::uint64_t> fixed_{0};    // Settings::hostBytes
    std::atomic<int> shortages_{0};           // chunkBytes() is halved so often
    std::atomic<std::int64_t> lacked_{0};     // when the last one was
    std::atomic<std::uint64_t> resident_{0}; // with what is on its way from the drive
    std::atomic<std::uint64_t> peak_{0};
    std::atomic<std::uint64_t> tick_{0};
    std::atomic<int> top_{0}; // one more than the highest slot ever used

    std::array<std::atomic<std::uint32_t>, MaximumBlocks> words_{};
    std::array<std::atomic<std::uint64_t>, MaximumBlocks> lastUse_{};
    std::array<std::atomic<std::uint8_t>, MaximumBlocks> transfers_{};
    std::vector<Block> blocks_;

    // Of the worker.
    ScratchSpace space_;
    std::uint64_t spilling_ = 0;
    std::int64_t soon_ = 0;      // when it has to look again
    std::int64_t looked_ = 0;    // at the resources
    std::int64_t pausedUntil_ = 0; // no writing after a failure
    int failures_ = 0;           // of writing, one after another
    std::vector<std::pair<std::uint64_t, std::uint64_t>> avoided_; // places where it failed
    std::atomic<bool> driveFull_{false};
    int spills_ = 0;
    int loads_ = 0;
    struct Clock {
        std::int64_t since = 0;
        std::uint64_t bytes = 0;
        double seconds = 0.0;
    };
    std::array<Clock, 2> clocks_; // reads, writes

    mutable std::mutex mutex_; // statistics_, and sleeping in acquire()
    std::condition_variable loaded_;
    Statistics statistics_;
    std::atomic<bool> stopping_{false};
    WakeSignal wake_;
    std::thread worker_;
};
