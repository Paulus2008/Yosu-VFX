#include "MemoryTierManager.h"

#include "backend/Concurrency/Parallel.h"

#include <QDir>
#include <QLoggingCategory>
#include <QStorageInfo>

#include <algorithm>
#include <chrono>
#include <cstring>
#include <limits>
#include <new>
#include <utility>

#include <zstd.h>

#if defined(_WIN32)
#define WIN32_LEAN_AND_MEAN
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <unistd.h>
#endif

namespace {

Q_LOGGING_CATEGORY(lcMemory, "fx.memory")

constexpr std::size_t CompressedPiece = std::size_t(1) << 20;
constexpr double UnknownSpeed = 3.0e9; // of the drive before it was measured
constexpr int MaximumSpills = 4; // under way at a time
// Compressed only if it saves this share: the drive then also reads less.
constexpr double WorthwhileSize = 0.85;
constexpr std::int64_t Millisecond = 1'000'000;
constexpr std::int64_t LookEvery = 1000 * Millisecond; // at what the computer has free
constexpr std::uint64_t LeastBudget = std::uint64_t(256) << 20;
constexpr int MaximumFailures = 9;  // of writing in a row: the drive is given up (some 5 s)
constexpr int MaximumReads = 6;     // of a block
constexpr std::int64_t LackPause = 50 * Millisecond; // until memory for a block is asked for again
constexpr int MaximumLacks = 1200;  // a minute
constexpr int MostShortages = 5;    // 64 MB pieces become 2 MB
constexpr std::int64_t ShortageOver = 20'000 * Millisecond; // one of them is forgotten
constexpr std::int64_t LongestPause = 2000 * Millisecond;
constexpr std::int64_t RetryDriveAfter = 30'000 * Millisecond;

// Tells a block that came back changed (the rounds of XXH64, four lanes).
std::uint64_t sumOf(const std::uint8_t* data, std::size_t bytes) {
    constexpr std::uint64_t P1 = 11400714785074694791ULL;
    constexpr std::uint64_t P2 = 14029467366897019727ULL;
    const auto round = [](std::uint64_t lane, std::uint64_t word) {
        lane += word * P2;
        return ((lane << 31) | (lane >> 33)) * P1;
    };
    std::uint64_t lanes[4] = {P1 + P2, P2, 0, 0ULL - P1};
    std::size_t at = 0;
    for (; at + 32 <= bytes; at += 32) {
        std::uint64_t words[4];
        std::memcpy(words, data + at, 32);
        for (int i = 0; i < 4; ++i) {
            lanes[i] = round(lanes[i], words[i]);
        }
    }
    std::uint64_t sum = bytes;
    for (const std::uint64_t lane : lanes) {
        sum = round(sum, lane);
    }
    for (; at < bytes; ++at) {
        sum = round(sum, data[at]);
    }
    return sum ^ (sum >> 29);
}

// Page-aligned memory without an owner of its own.
struct AlignedBlock final : FrameBufferBlock {
    explicit AlignedBlock(std::size_t bytes) {
        size = ScratchFile::aligned(bytes);
        data = static_cast<std::uint8_t*>(::operator new(size, std::align_val_t(ScratchFile::Alignment), std::nothrow));
    }
    ~AlignedBlock() override { ::operator delete(data, std::align_val_t(ScratchFile::Alignment)); }
};

std::shared_ptr<FrameBufferBlock> alignedBlock(std::size_t bytes) {
    auto block = std::make_shared<AlignedBlock>(bytes);
    return block->data ? block : nullptr;
}

std::int64_t now() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(std::chrono::steady_clock::now().time_since_epoch())
        .count();
}

int pieceCount(std::size_t bytes) { return static_cast<int>((bytes + CompressedPiece - 1) / CompressedPiece); }

std::mutex sharedMutex;
std::weak_ptr<MemoryTierManager> sharedManager;
MemoryTierManager::Settings sharedSettings;

std::uint64_t budgetOf(const MemoryTierManager::Settings& settings, std::uint64_t alreadyUsed) {
    if (settings.hostBytes > 0) {
        return settings.hostBytes;
    }
    const std::uint64_t free = MemoryTierManager::freeHostMemory() + alreadyUsed;
    return static_cast<std::uint64_t>(static_cast<double>(free) * std::clamp(settings.hostShare, 0.05, 0.9));
}

QString directoryOf(const MemoryTierManager::Settings& settings) {
    return settings.scratchDirectory.isEmpty() ? QDir::tempPath() : settings.scratchDirectory;
}
// What the scratch file may take: a tenth of the drive stays free.
std::uint64_t placeOn(const MemoryTierManager::Settings& settings, std::uint64_t alreadyTaken) {
    const QStorageInfo storage(directoryOf(settings));
    const auto free = static_cast<std::uint64_t>(std::max<qint64>(0, storage.bytesAvailable() - storage.bytesTotal() / 10));
    return std::min(settings.scratchBytes, alreadyTaken + free);
}

#if defined(_WIN32)
// The RAM and the paging files as large as they may get. One that Windows looks after grows to
// three times the RAM, or an eighth of its drive.
std::uint64_t mostPromised(std::uint64_t ram) {
    wchar_t files[2048] = {};
    DWORD bytes = sizeof(files) - 2 * sizeof(wchar_t);
    if (RegGetValueW(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Control\\Session Manager\\Memory Management", L"PagingFiles", RRF_RT_REG_MULTI_SZ, nullptr, files, &bytes) != ERROR_SUCCESS) {
        return 0;
    }
    std::uint64_t sum = ram;
    for (const wchar_t* each = files; *each; each += wcslen(each) + 1) { // "C:\pagefile.sys 1024 8192", "?:\pagefile.sys"
        const QStringList parts = QString::fromWCharArray(each).split(QLatin1Char(' '), Qt::SkipEmptyParts);
        const std::uint64_t fixed = parts.size() >= 3 ? parts.last().toULongLong() << 20 : 0;
        const QString drive = parts.isEmpty() || parts.first().startsWith(QLatin1Char('?')) ? QDir::rootPath() : parts.first().left(3);
        const QStorageInfo storage(drive);
        const auto total = static_cast<std::uint64_t>(std::max<qint64>(storage.bytesTotal(), 0));
        sum += fixed > 0 ? fixed : std::min({3 * ram, total / 8, static_cast<std::uint64_t>(std::max<qint64>(storage.bytesAvailable(), 0)) / 2});
    }
    return sum;
}
#endif

} // namespace

// --- TierBlock ------------------------------------------------------------------

TierBlock::Data TierBlock::tryAcquire() const { return manager_ ? manager_->tryAcquire(slot_) : nullptr; }
void TierBlock::prefetch() const {
    if (!manager_) {
        return;
    }
    const auto index = static_cast<std::size_t>(slot_);
    if (MemoryTierManager::stateOf(manager_->words_[index].load(std::memory_order_acquire)) == MemoryTierManager::Spilled && manager_->take(manager_->blocks_[index].bytes)) {
        manager_->request(slot_, true);
    }
}
TierBlock::Data TierBlock::acquire() const { return manager_ ? manager_->acquire(slot_) : nullptr; }

void TierBlock::reset() {
    if (manager_) {
        manager_->drop(slot_);
        manager_.reset();
    }
}

// --- Creation -------------------------------------------------------------------

std::uint64_t MemoryTierManager::freeHostMemory() {
#if defined(_WIN32)
    MEMORYSTATUSEX status{};
    status.dwLength = sizeof(status);
    // What the system may still promise counts as well: once that is gone nothing can be had,
    // whatever RAM is free.
    if (!GlobalMemoryStatusEx(&status)) {
        return std::uint64_t(2) << 30;
    }
    static const std::uint64_t most = mostPromised(status.ullTotalPhys);
    const std::uint64_t grows = most > status.ullTotalPageFile ? most - status.ullTotalPageFile : 0;
    return std::min(status.ullAvailPhys, status.ullAvailPageFile + grows);
#else
    const long pages = sysconf(_SC_AVPHYS_PAGES);
    const long size = sysconf(_SC_PAGESIZE);
    return pages > 0 && size > 0 ? static_cast<std::uint64_t>(pages) * static_cast<std::uint64_t>(size)
                                 : std::uint64_t(2) << 30;
#endif
}

std::shared_ptr<MemoryTierManager> MemoryTierManager::shared() {
    const std::lock_guard<std::mutex> lock(sharedMutex);
    std::shared_ptr<MemoryTierManager> manager = sharedManager.lock();
    if (!manager) {
        manager = create(sharedSettings);
        sharedManager = manager;
    }
    return manager;
}

void MemoryTierManager::configureShared(const Settings& settings) {
    const std::lock_guard<std::mutex> lock(sharedMutex);
    sharedSettings = settings;
    if (const std::shared_ptr<MemoryTierManager> manager = sharedManager.lock()) {
        manager->setHostBudget(settings);
        manager->wake_.notify();
    }
}

std::shared_ptr<MemoryTierManager> MemoryTierManager::create(const Settings& settings, std::unique_ptr<ScratchFile> drive) {
    return std::shared_ptr<MemoryTierManager>(new MemoryTierManager(settings, std::move(drive)));
}

MemoryTierManager::MemoryTierManager(const Settings& settings, std::unique_ptr<ScratchFile> drive)
    : settings_(settings), scratch_(std::move(drive)), blocks_(MaximumBlocks) {
    setHostBudget(settings);
    if (settings.spill) {
        QString error;
        if (!scratch_) {
            scratch_ = ScratchFile::create(directoryOf(settings), &error);
        }
        if (scratch_) {
            space_.setLimit(placeOn(settings, 0));
        } else {
            qCWarning(lcMemory).noquote() << "No scratch file, caches stay in RAM:" << error;
        }
    }
    worker_ = std::thread([this] { work(); });
}

MemoryTierManager::~MemoryTierManager() {
    stopping_.store(true, std::memory_order_release);
    wake_.notify();
    worker_.join();
    scratch_.reset(); // waits for its transfers, which use blocks_
}

// --- Any thread -----------------------------------------------------------------

TierBlock MemoryTierManager::put(TierBlock::Data data, std::size_t bytes,
                                 std::shared_ptr<FrameBufferAllocator> allocator) {
    if (!data || bytes == 0) {
        return {};
    }
    for (int slot = 0; slot < MaximumBlocks; ++slot) {
        const auto index = static_cast<std::size_t>(slot);
        std::uint32_t expected = Free;
        if (words_[index].load(std::memory_order_relaxed) != Free ||
            !words_[index].compare_exchange_strong(expected, Claimed, std::memory_order_acq_rel)) {
            continue;
        }
        Block& block = blocks_[index];
        block.data = std::move(data);
        block.allocator = std::move(allocator);
        block.bytes = bytes;
        lastUse_[index].store(tick_.fetch_add(1, std::memory_order_relaxed) + 1, std::memory_order_relaxed);
        for (int top = top_.load(); top <= slot && !top_.compare_exchange_weak(top, slot + 1);) {
        }
        words_[index].store(Resident, std::memory_order_release);
        const std::uint64_t resident = reside(bytes);
        if (canSpill() && static_cast<double>(resident) > HighWater * static_cast<double>(hostBudget())) {
            wake_.notify();
        }
        return TierBlock(shared_from_this(), slot);
    }
    return {};
}

TierBlock::Data MemoryTierManager::tryAcquire(int slot) {
    const auto index = static_cast<std::size_t>(slot);
    std::atomic<std::uint32_t>& word = words_[index];
    std::uint32_t seen = word.load(std::memory_order_acquire);
    for (;;) {
        const std::uint32_t state = stateOf(seen);
        if (state == Resident || state == Spilling) {
            if (word.compare_exchange_weak(seen, seen + Reader, std::memory_order_acq_rel)) {
                TierBlock::Data data = blocks_[index].data;
                lastUse_[index].store(tick_.fetch_add(1, std::memory_order_relaxed) + 1, std::memory_order_relaxed);
                word.fetch_sub(Reader, std::memory_order_acq_rel);
                return data;
            }
        } else if (state == Spilled) {
            request(slot, false);
            return {};
        } else {
            return {}; // on its way, or lost
        }
    }
}

void MemoryTierManager::request(int slot, bool counted) {
    const auto index = static_cast<std::size_t>(slot);
    const std::size_t bytes = blocks_[index].bytes;
    std::uint32_t spilled = Spilled;
    if (!words_[index].compare_exchange_strong(spilled, Requested, std::memory_order_acq_rel)) {
        resident_.fetch_sub(counted ? bytes : 0, std::memory_order_relaxed); // somebody else did
        return;
    }
    if (!counted) {
        reside(bytes);
    }
    wake_.notify();
}

TierBlock::Data MemoryTierManager::acquire(int slot) {
    const auto index = static_cast<std::size_t>(slot);
    for (;;) {
        if (stateOf(words_[index].load(std::memory_order_acquire)) == Spilled) {
            // Many threads may read at once: each takes its room before it asks. Without
            // any it has to come all the same.
            request(slot, waitForRoom(blocks_[index].bytes, 2.0, true));
        }
        if (TierBlock::Data data = tryAcquire(slot)) {
            return data;
        }
        std::unique_lock<std::mutex> lock(mutex_);
        const auto waiting = [&] {
            const std::uint32_t state = stateOf(words_[index].load(std::memory_order_acquire));
            return state == Requested || state == Loading;
        };
        loaded_.wait(lock, [&] { return !waiting(); });
        if (stateOf(words_[index].load(std::memory_order_acquire)) == Failed) {
            return {};
        }
    }
}

void MemoryTierManager::drop(int slot) {
    const auto index = static_cast<std::size_t>(slot);
    std::atomic<std::uint32_t>& word = words_[index];
    std::uint32_t seen = word.load(std::memory_order_acquire);
    for (;;) {
        const bool mine = seen == Resident; // nobody reads or moves it
        if (word.compare_exchange_weak(seen, mine ? Claimed : seen | Dropped, std::memory_order_acq_rel)) {
            if (mine) {
                resident_.fetch_sub(blocks_[index].bytes, std::memory_order_relaxed);
                blocks_[index] = {};
                word.store(Free, std::memory_order_release);
            } else {
                wake_.notify(); // the worker frees it
            }
            return;
        }
    }
}

MemoryTierManager::Statistics MemoryTierManager::statistics() const {
    const std::lock_guard<std::mutex> lock(mutex_);
    Statistics result = statistics_;
    result.residentBytes = resident_.load(std::memory_order_relaxed);
    result.peakBytes = peak_.load(std::memory_order_relaxed);
    return result;
}

std::uint64_t MemoryTierManager::reside(std::uint64_t bytes) {
    const std::uint64_t now = resident_.fetch_add(bytes, std::memory_order_relaxed) + bytes;
    for (std::uint64_t peak = peak_.load(std::memory_order_relaxed); now > peak && !peak_.compare_exchange_weak(peak, now, std::memory_order_relaxed);) {
    }
    return now;
}

bool MemoryTierManager::take(std::uint64_t bytes) noexcept {
    std::uint64_t taken = resident_.load(std::memory_order_relaxed);
    while (taken + bytes <= hostBudget()) {
        if (resident_.compare_exchange_weak(taken, taken + bytes, std::memory_order_relaxed)) {
            reside(0);
            return true;
        }
    }
    return false;
}

bool MemoryTierManager::waitForRoom(std::uint64_t bytes, double longestStandstill, bool takes) {
    std::uint64_t before = resident_.load(std::memory_order_relaxed);
    std::int64_t since = now();
    for (;;) {
        if (takes ? take(bytes) : fits(bytes)) {
            return true;
        }
        if (!canSpill() || driveFull_.load(std::memory_order_relaxed)) {
            return false;
        }
        const std::uint64_t resident = resident_.load(std::memory_order_relaxed);
        if (resident != before) {
            before = resident;
            since = now();
        } else if (static_cast<double>(now() - since) > longestStandstill * 1e9) {
            return false; // all of it is held by somebody
        }
        wake_.notify();
        std::unique_lock<std::mutex> lock(mutex_);
        loaded_.wait_for(lock, std::chrono::milliseconds(20));
    }
}

// --- The worker -----------------------------------------------------------------

void MemoryTierManager::work() {
    lowerThreadPriority();
    while (!stopping_.load(std::memory_order_acquire)) {
        // Transfers wake the worker when they end.
        const std::int64_t wait = std::clamp<std::int64_t>((soon_ - now()) / Millisecond + 1, 1, 1000);
        wake_.wait(static_cast<int>(wait));
        soon_ = now() + LookEvery;
        followResources();
        const int top = top_.load(std::memory_order_acquire);
        bool changed = false;
        // Loads first: somebody waits for them.
        for (int slot = 0; slot < top; ++slot) {
            changed = service(slot) || changed;
        }
        spillOldest();
        if (changed) {
            {
                const std::lock_guard<std::mutex> lock(mutex_);
                statistics_.scratchBytes = space_.used();
            }
            loaded_.notify_all();
        }
    }
}

void MemoryTierManager::setHostBudget(const Settings& settings) {
    const std::uint64_t held = heldBack_.load(std::memory_order_relaxed);
    const std::uint64_t given = budgetOf(settings, resident_.load(std::memory_order_relaxed));
    budget_.store(held > 0 ? std::min(given, held) : given, std::memory_order_relaxed);
    fixed_.store(settings.hostBytes, std::memory_order_relaxed);
    hostShare_.store(settings.hostBytes > 0 ? 0.0 : settings.hostShare, std::memory_order_relaxed);
}

void MemoryTierManager::holdBack(std::uint64_t bytes) {
    heldBack_.store(bytes, std::memory_order_relaxed);
    const std::uint64_t fixed = fixed_.load(std::memory_order_relaxed);
    if (bytes > 0) {
        budget_.store(std::min(fixed > 0 ? fixed : hostBudget(), bytes), std::memory_order_relaxed);
    } else if (fixed > 0) {
        budget_.store(fixed, std::memory_order_relaxed);
    } // else followResources() lets it grow
    wake_.notify();
}

void MemoryTierManager::noteShortage() noexcept {
    // Several at the same moment are one.
    std::int64_t last = lacked_.load(std::memory_order_relaxed);
    const std::int64_t time = now();
    if ((last == 0 || time - last > LackPause) && lacked_.compare_exchange_strong(last, time, std::memory_order_relaxed)) {
        shortages_.store(std::min(shortages_.load(std::memory_order_relaxed) + 1, MostShortages), std::memory_order_relaxed);
    }
}

// Other programs take and give back memory and drive while this one runs.
void MemoryTierManager::followResources() {
    if (now() - looked_ < LookEvery) {
        return;
    }
    looked_ = now();
    if (const int shortages = shortages_.load(std::memory_order_relaxed); shortages > 0 && now() - lacked_.load(std::memory_order_relaxed) > ShortageOver) {
        shortages_.store(shortages - 1, std::memory_order_relaxed);
        lacked_.store(now(), std::memory_order_relaxed);
    }
    if (const double share = hostShare_.load(std::memory_order_relaxed); share > 0.0) {
        Settings settings;
        settings.hostShare = share;
        const std::uint64_t most = heldBack_.load(std::memory_order_relaxed);
        const std::uint64_t least = std::max(budgetOf(settings, resident_.load(std::memory_order_relaxed)), LeastBudget);
        const std::uint64_t wanted = most > 0 ? std::min(least, most) : least;
        std::uint64_t budget = hostBudget();
        // Less at once, more step by step: what others just let go they may take again.
        budget_.compare_exchange_strong(budget, wanted < budget ? wanted : budget + (wanted - budget + 1) / 2, std::memory_order_relaxed);
    }
    if (scratch_ && (space_.used() > 0 || driveFull_)) {
        space_.setLimit(placeOn(settings_, space_.end()));
        driveFull_ = false; // tried again
    }
}

// Moves a slot on if something is to be done for it.
bool MemoryTierManager::service(int slot) {
    const auto index = static_cast<std::size_t>(slot);
    const std::uint32_t word = words_[index].load(std::memory_order_acquire);
    const std::uint32_t state = stateOf(word);
    if (state == Spilling || state == Loading) {
        const std::uint8_t transfer = transfers_[index].exchange(None, std::memory_order_acq_rel);
        if (transfer == None) {
            return false;
        }
        state == Spilling ? endSpill(slot, transfer == Succeeded) : endLoad(slot, transfer == Succeeded);
        return true;
    }
    if (word & Dropped) {
        if (state != Resident || word < Reader) {
            freeSlot(slot);
            return true;
        }
        wake_.notify(); // a reader is just leaving
        return false;
    }
    if (state == Requested) {
        if (blocks_[index].notBefore > now()) {
            wakeAt(blocks_[index].notBefore);
            return false;
        }
        beginLoad(slot);
        return true;
    }
    return false;
}

void MemoryTierManager::freeSlot(int slot) {
    const auto index = static_cast<std::size_t>(slot);
    Block& block = blocks_[index];
    const std::uint32_t state = stateOf(words_[index].load(std::memory_order_acquire));
    if (state == Resident || state == Requested) {
        resident_.fetch_sub(block.bytes, std::memory_order_relaxed);
    }
    releasePlace(block);
    block = {};
    words_[index].store(Free, std::memory_order_release);
}

void MemoryTierManager::releasePlace(Block& block) {
    if (block.stored > 0) {
        space_.free(block.offset, block.stored);
        block.stored = 0;
        driveFull_ = false;
    }
    block.pieces.clear();
}

void MemoryTierManager::spillOldest() {
    if (!scratch_ || driveFull_) {
        return;
    }
    if (pausedUntil_ > now()) {
        wakeAt(pausedUntil_);
        return;
    }
    const int mostSpills = failures_ > 0 ? 1 : MaximumSpills; // one to see whether it works again
    const auto budget = static_cast<double>(hostBudget());
    const auto remaining = [this] { return static_cast<double>(resident_.load(std::memory_order_relaxed) - spilling_); };
    if (remaining() <= HighWater * budget && spills_ == 0) {
        return;
    }
    const int top = top_.load(std::memory_order_acquire);
    std::uint64_t after = 0;
    while (remaining() > LowWater * budget && spills_ < mostSpills) {
        // The slot unused for longest; those held elsewhere free nothing.
        int oldest = -1;
        std::uint64_t least = std::numeric_limits<std::uint64_t>::max();
        for (int slot = 0; slot < top; ++slot) {
            const auto index = static_cast<std::size_t>(slot);
            const std::uint64_t used = lastUse_[index].load(std::memory_order_relaxed);
            if (used > after && used < least && words_[index].load(std::memory_order_relaxed) == Resident) {
                oldest = slot;
                least = used;
            }
        }
        if (oldest < 0) {
            return;
        }
        after = least;
        if (!beginSpill(oldest) && driveFull_) {
            return;
        }
    }
}

bool MemoryTierManager::beginSpill(int slot) {
    const auto index = static_cast<std::size_t>(slot);
    std::uint32_t expected = Resident;
    if (!words_[index].compare_exchange_strong(expected, Spilling, std::memory_order_acq_rel)) {
        return false;
    }
    Block& block = blocks_[index];
    const auto giveBack = [&] {
        block.staging.reset();
        block.pieces.clear();
        block.stored = 0;
        // Readers and a drop may have come meanwhile: only the state changes.
        words_[index].fetch_xor(Spilling ^ Resident, std::memory_order_acq_rel);
        return false;
    };
    if (block.data.use_count() > 1) {
        return giveBack();
    }
    const std::uint8_t* source = block.data->data;
    std::size_t bytes = ScratchFile::aligned(block.bytes);

    const Clock& clock = clocks_[1];
    const double speed = clock.seconds > 0.05 ? static_cast<double>(clock.bytes) / clock.seconds : UnknownSpeed;
    if (speed < settings_.compressBelow) {
        // Pieces side by side, then moved together.
        const int count = pieceCount(block.bytes);
        const std::size_t bound = ZSTD_compressBound(CompressedPiece);
        std::shared_ptr<FrameBufferBlock> packed = alignedBlock(bound * static_cast<std::size_t>(count));
        std::vector<std::uint32_t> sizes(static_cast<std::size_t>(count));
        std::atomic<bool> failed{!packed};
        if (packed) {
            parallelFor(count, [&](int begin, int end) {
                for (int i = begin; i < end; ++i) {
                    const std::size_t first = static_cast<std::size_t>(i) * CompressedPiece;
                    const std::size_t size = ZSTD_compress(packed->data + static_cast<std::size_t>(i) * bound, bound,
                                                           source + first, std::min(CompressedPiece, block.bytes - first), 1);
                    if (ZSTD_isError(size)) {
                        failed = true;
                    } else {
                        sizes[static_cast<std::size_t>(i)] = static_cast<std::uint32_t>(size);
                    }
                }
            }, 1);
        }
        std::size_t total = 0;
        for (const std::uint32_t size : sizes) {
            total += size;
        }
        if (!failed && static_cast<double>(total) < WorthwhileSize * static_cast<double>(block.bytes)) {
            std::size_t at = 0;
            for (std::size_t i = 0; i < sizes.size(); ++i) {
                std::memmove(packed->data + at, packed->data + i * bound, sizes[i]);
                at += sizes[i];
            }
            block.pieces = std::move(sizes);
            block.staging = std::move(packed);
            source = block.staging->data;
            bytes = ScratchFile::aligned(total);
        }
    }
    if (!block.staging && (!ScratchFile::isAligned(source) || block.data->size < bytes)) {
        block.staging = alignedBlock(bytes);
        if (!block.staging) {
            return giveBack();
        }
        std::memcpy(block.staging->data, source, block.bytes);
        source = block.staging->data;
    }
    const std::optional<std::uint64_t> offset = space_.allocate(bytes);
    if (!offset) {
        driveFull_ = true; // until a place gets free; the caches drop blocks
        return giveBack();
    }
    block.offset = *offset;
    block.stored = bytes;
    block.used = lastUse_[index].load(std::memory_order_relaxed);
    block.sum = sumOf(source, bytes);
    spilling_ += block.bytes;
    ++spills_;
    this->clock(true, 0, 1);
    scratch_->write(block.offset, source, bytes, [this, index](bool succeeded) {
        transfers_[index].store(succeeded ? Succeeded : Broken, std::memory_order_release);
        wake_.notify();
    });
    return true;
}

void MemoryTierManager::endSpill(int slot, bool succeeded) {
    const auto index = static_cast<std::size_t>(slot);
    Block& block = blocks_[index];
    spilling_ -= block.bytes;
    --spills_;
    clock(true, succeeded ? block.stored : 0, -1);
    const bool compressed = !block.pieces.empty();
    const std::uint64_t stored = block.stored;
    block.staging.reset();
    if (succeeded) {
        for (const auto& [offset, bytes] : avoided_) {
            space_.free(offset, bytes);
        }
        avoided_.clear();
        failures_ = 0;
        scratchFailed_.store(false, std::memory_order_relaxed);
    } else {
        // It is still in RAM: later once more, and not to the same place.
        avoided_.emplace_back(block.offset, block.stored);
        block.stored = 0;
        block.pieces.clear();
        if (pausedUntil_ <= now()) { // those under way with it count as one
            ++failures_;
            const bool givenUp = failures_ >= MaximumFailures;
            pausedUntil_ = now() + (givenUp ? RetryDriveAfter : std::min((5 * Millisecond) << failures_, LongestPause));
            if (givenUp && !scratchFailed_.exchange(true, std::memory_order_relaxed)) {
                qCWarning(lcMemory) << "Writing to the scratch drive keeps failing; caches stay in RAM.";
            }
        }
        const std::lock_guard<std::mutex> lock(mutex_);
        ++statistics_.repeated;
    }
    std::uint32_t expected = Spilling;
    if (succeeded && lastUse_[index].load(std::memory_order_relaxed) == block.used &&
        words_[index].compare_exchange_strong(expected, Spilled, std::memory_order_acq_rel)) {
        // Requests from now on are served by this thread, after this.
        block.data.reset();
        resident_.fetch_sub(block.bytes, std::memory_order_relaxed);
        const std::lock_guard<std::mutex> lock(mutex_);
        ++statistics_.spilled;
        statistics_.written += stored;
        statistics_.compressed += compressed ? 1 : 0;
        return;
    }
    // Used or dropped meanwhile: it stays (a drop is seen next time).
    releasePlace(block);
    words_[index].fetch_xor(Spilling ^ Resident, std::memory_order_acq_rel);
    wake_.notify();
}

void MemoryTierManager::beginLoad(int slot) {
    const auto index = static_cast<std::size_t>(slot);
    Block& block = blocks_[index];
    words_[index].fetch_xor(Requested ^ Loading, std::memory_order_acq_rel);
    // Straight into memory of the owner's kind if the drive can write there.
    const auto bytes = static_cast<std::size_t>(block.stored);
    std::shared_ptr<FrameBufferBlock> target;
    if (block.pieces.empty() && block.allocator) {
        target = block.allocator->allocate(bytes);
    }
    if (!target || !ScratchFile::isAligned(target->data) || target->size < bytes) {
        target = alignedBlock(bytes);
    }
    if (!target) {
        lackLoad(slot);
        return;
    }
    block.staging = std::move(target);
    ++loads_;
    clock(false, 0, 1);
    scratch_->read(block.offset, block.staging->data, bytes, [this, index](bool succeeded) {
        transfers_[index].store(succeeded ? Succeeded : Broken, std::memory_order_release);
        wake_.notify();
    });
}

// There was no memory to load it into. It is safe on the drive: others move there, and it
// is tried again for quite a while before it counts as lost.
void MemoryTierManager::lackLoad(int slot) {
    const auto index = static_cast<std::size_t>(slot);
    Block& block = blocks_[index];
    block.staging.reset();
    noteShortage();
    if (++block.lacks > MaximumLacks) {
        endLoad(slot, false);
        return;
    }
    block.notBefore = now() + LackPause;
    wakeAt(block.notBefore);
    words_[index].fetch_xor(Loading ^ Requested, std::memory_order_acq_rel);
    const std::lock_guard<std::mutex> lock(mutex_);
    ++statistics_.repeated;
}

void MemoryTierManager::endLoad(int slot, bool succeeded) {
    const auto index = static_cast<std::size_t>(slot);
    Block& block = blocks_[index];
    if (block.staging) {
        --loads_;
        clock(false, succeeded ? block.stored : 0, -1);
    }
    std::shared_ptr<FrameBufferBlock> data = std::move(block.staging);
    block.staging.reset();
    succeeded = succeeded && sumOf(data->data, static_cast<std::size_t>(block.stored)) == block.sum;
    if (succeeded && !block.pieces.empty()) {
        std::shared_ptr<FrameBufferBlock> target = block.allocator ? block.allocator->allocate(block.bytes) : nullptr;
        if (!target) {
            target = alignedBlock(block.bytes);
        }
        if (!target) {
            data.reset();
            lackLoad(slot);
            return;
        }
        std::vector<std::size_t> offsets(block.pieces.size(), 0);
        for (std::size_t i = 1; i < offsets.size(); ++i) {
            offsets[i] = offsets[i - 1] + block.pieces[i - 1];
        }
        std::atomic<bool> failed{false};
        parallelFor(static_cast<int>(offsets.size()), [&](int begin, int end) {
            for (int i = begin; i < end; ++i) {
                const auto piece = static_cast<std::size_t>(i);
                const std::size_t first = piece * CompressedPiece;
                const std::size_t size = std::min(CompressedPiece, block.bytes - first);
                if (ZSTD_decompress(target->data + first, size, data->data + offsets[piece], block.pieces[piece]) != size) {
                    failed = true;
                }
            }
        }, 1);
        succeeded = !failed;
        data = std::move(target);
    }
    if (!succeeded && ++block.tries < MaximumReads) { // what is on the drive may be fine
        block.notBefore = now() + ((10 * Millisecond) << block.tries);
        wakeAt(block.notBefore);
        words_[index].fetch_xor(Loading ^ Requested, std::memory_order_acq_rel);
        const std::lock_guard<std::mutex> lock(mutex_);
        ++statistics_.repeated;
        return;
    }
    const std::uint64_t stored = block.stored;
    releasePlace(block);
    block.tries = 0;
    block.lacks = 0;
    block.notBefore = 0;
    if (succeeded) {
        block.data = std::move(data);
        lastUse_[index].store(tick_.fetch_add(1, std::memory_order_relaxed) + 1, std::memory_order_relaxed);
    } else {
        resident_.fetch_sub(block.bytes, std::memory_order_relaxed);
        qCWarning(lcMemory) << "A block could not be read back from the scratch drive.";
    }
    words_[index].fetch_xor(Loading ^ (succeeded ? Resident : Failed), std::memory_order_acq_rel);
    const std::lock_guard<std::mutex> lock(mutex_);
    statistics_.loaded += succeeded ? 1 : 0;
    statistics_.read += succeeded ? stored : 0;
}

// Speed of the drive while at least one transfer is under way. Called with
// the count of transfers already changed.
void MemoryTierManager::clock(bool writing, std::uint64_t bytes, int change) {
    Clock& clock = clocks_[writing ? 1 : 0];
    const int active = writing ? spills_ : loads_;
    if (change > 0) {
        if (active == 1) {
            clock.since = now();
        }
        return;
    }
    const std::int64_t time = now();
    clock.seconds += static_cast<double>(time - clock.since) / 1e9;
    clock.since = time;
    clock.bytes += bytes;
    const double speed = clock.seconds > 0.0 ? static_cast<double>(clock.bytes) / clock.seconds : 0.0;
    if (clock.seconds > 4.0) { // the recent past counts
        clock.seconds *= 0.5;
        clock.bytes /= 2;
    }
    const std::lock_guard<std::mutex> lock(mutex_);
    (writing ? statistics_.writeSpeed : statistics_.readSpeed) = speed;
}
