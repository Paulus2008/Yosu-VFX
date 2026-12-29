// The memory tiers of the caches: ScratchSpace against a simple model,
// ScratchFile, and the MemoryTierManager: blocks keep their contents over
// spilling, compression and loading, the RAM stays within its budget, many
// threads at once, readers never wait, and the speed of the drive.

#include "Support/TestCheck.h"
#include "backend/Memory/MemoryTierManager.h"

#include <QTemporaryDir>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cstring>
#include <cstdlib>
#include <functional>
#include <future>
#include <new>
#include <random>
#include <thread>

using fxtest::check;
using fxtest::require;

namespace {

constexpr std::size_t Megabyte = std::size_t(1) << 20;
std::atomic<bool> shortage{false}; // of memory for large blocks

struct HeapBlock final : FrameBufferBlock {
    explicit HeapBlock(std::size_t bytes) : memory(bytes) {
        data = memory.data();
        size = bytes;
    }
    std::vector<std::uint8_t> memory;
};

class HeapAllocator final : public FrameBufferAllocator {
public:
    std::shared_ptr<FrameBufferBlock> allocate(std::size_t size) override {
        ++count;
        return std::make_shared<HeapBlock>(size);
    }
    std::atomic<int> count{0};
};

// `noise`: does not compress; otherwise like a picture with flat areas.
std::shared_ptr<HeapBlock> filled(std::size_t bytes, std::uint32_t seed, bool noise) {
    auto block = std::make_shared<HeapBlock>(bytes);
    auto* words = reinterpret_cast<std::uint32_t*>(block->data);
    std::uint32_t value = seed * 2654435761U + 1U;
    for (std::size_t i = 0; i < bytes / 4; ++i) {
        value = value * 1664525U + 1013904223U;
        words[i] = noise ? value ^ (value >> 13) : seed + static_cast<std::uint32_t>(i / 64);
    }
    return block;
}

bool holds(const FrameBufferBlock& block, std::size_t bytes, std::uint32_t seed, bool noise) {
    return std::equal(block.data, block.data + bytes, filled(bytes, seed, noise)->data);
}

template <typename Condition>
bool waitFor(Condition condition, int milliseconds = 10000) {
    for (int i = 0; i < milliseconds; ++i) {
        if (condition()) {
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    return false;
}

} // namespace

// What the manager takes its own blocks from.
void* operator new(std::size_t bytes, std::align_val_t alignment, const std::nothrow_t&) noexcept {
    if (shortage.load() && bytes >= Megabyte / 256) {
        return nullptr;
    }
#if defined(_WIN32)
    return _aligned_malloc(bytes, static_cast<std::size_t>(alignment)); // what the aligned delete expects
#else
    return std::aligned_alloc(static_cast<std::size_t>(alignment), bytes);
#endif
}

namespace {

void testSpace() {
    ScratchSpace space(1000);
    std::mt19937 random(1);
    std::vector<std::pair<std::uint64_t, std::uint64_t>> taken;
    std::uint64_t used = 0;
    bool separate = true;
    for (int i = 0; i < 20000; ++i) {
        if (random() % 2 == 0) {
            const std::uint64_t bytes = 1 + random() % 90;
            if (const auto offset = space.allocate(bytes)) {
                for (const auto& [other, size] : taken) {
                    separate = separate && (*offset + bytes <= other || other + size <= *offset);
                }
                separate = separate && *offset + bytes <= 1000;
                taken.emplace_back(*offset, bytes);
                used += bytes;
            }
        } else if (!taken.empty()) {
            const std::size_t index = random() % taken.size();
            space.free(taken[index].first, taken[index].second);
            used -= taken[index].second;
            taken.erase(taken.begin() + static_cast<std::ptrdiff_t>(index));
        }
    }
    check(separate && space.used() == used, QStringLiteral("Places on the drive overlap."));
    for (const auto& [offset, bytes] : taken) {
        space.free(offset, bytes);
    }
    check(space.used() == 0 && space.end() == 0, QStringLiteral("Freed places are joined again."));
}

void testFile(const QString& directory) {
    QString error;
    check(!ScratchFile::create(directory + QStringLiteral("/missing/folder"), &error) && !error.isEmpty(),
          QStringLiteral("A missing folder is an error."));
    const std::unique_ptr<ScratchFile> file = ScratchFile::create(directory, &error);
    require(file != nullptr, error);
    constexpr std::size_t Bytes = 256 * Megabyte;
    const auto memory = filled(Bytes + 2 * ScratchFile::Alignment, 7, true);
    const auto alignedStart = [](std::uint8_t* data) {
        return reinterpret_cast<std::uint8_t*>(ScratchFile::aligned(reinterpret_cast<std::uintptr_t>(data)));
    };
    std::uint8_t* source = alignedStart(memory->data);
    const auto target = std::make_shared<HeapBlock>(Bytes + ScratchFile::Alignment);
    const auto run = [](const char* label, const auto& transfer) {
        std::promise<bool> done;
        const auto start = std::chrono::steady_clock::now();
        transfer([&done](bool succeeded) { done.set_value(succeeded); });
        const bool succeeded = done.get_future().get();
        const double seconds = std::chrono::duration<double>(std::chrono::steady_clock::now() - start).count();
        std::printf("scratch drive, %s: %.2f GB/s\n", label, static_cast<double>(Bytes) / 1e9 / seconds);
        return succeeded;
    };
    check(run("write", [&](auto done) { file->write(0, source, Bytes, done); }) &&
              run("read", [&](auto done) { file->read(0, alignedStart(target->data), Bytes, done); }) &&
              std::equal(source, source + Bytes, alignedStart(target->data)),
          QStringLiteral("The scratch file returns something else."));
    check(!run("read past the end", [&](auto done) { file->read(4 * Bytes, alignedStart(target->data), Megabyte, done); }),
          QStringLiteral("Reading past the end must fail."));
}

MemoryTierManager::Settings settingsFor(const QString& directory, std::uint64_t budget, double compressBelow) {
    MemoryTierManager::Settings settings;
    settings.hostBytes = budget;
    settings.scratchDirectory = directory;
    settings.scratchBytes = 1024 * Megabyte;
    settings.compressBelow = compressBelow;
    return settings;
}

void testContents(const QString& directory) {
    constexpr int Blocks = 40;
    constexpr std::size_t Bytes = 5 * Megabyte + 1234; // no multiple of a page
    for (const bool compress : {false, true}) {
        const auto manager = MemoryTierManager::create(settingsFor(directory, 60 * Megabyte, compress ? 1e18 : 0.0));
        require(manager->canSpill(), QStringLiteral("No scratch file."));
        const auto allocator = std::make_shared<HeapAllocator>();
        std::vector<TierBlock> blocks;
        for (int i = 0; i < Blocks; ++i) {
            blocks.push_back(manager->put(filled(Bytes, static_cast<std::uint32_t>(i), i % 2 == 0), Bytes,
                                          i % 3 == 0 ? nullptr : allocator));
        }
        check(waitFor([&] { return manager->statistics().residentBytes <= 45 * Megabyte; }),
              QStringLiteral("The RAM stays above the high-water mark."));
        const MemoryTierManager::Statistics spilled = manager->statistics();
        check(spilled.spilled >= Blocks / 2 && (spilled.compressed > 0) == compress,
              QStringLiteral("%1 blocks spilled, %2 compressed.").arg(spilled.spilled).arg(spilled.compressed));
        if (compress) {
            check(spilled.scratchBytes < spilled.spilled * Bytes * 3 / 4, QStringLiteral("Compression saves nothing."));
        }
        // A held block stays where it is.
        const TierBlock::Data held = blocks[0].acquire();
        bool equal = held && holds(*held, Bytes, 0, true);
        for (int round = 0; round < 2; ++round) {
            for (int i = 0; i < Blocks; ++i) {
                const TierBlock::Data data = blocks[static_cast<std::size_t>(i)].acquire();
                equal = equal && data && holds(*data, Bytes, static_cast<std::uint32_t>(i), i % 2 == 0);
            }
        }
        check(equal, QStringLiteral("A block came back changed (compressed: %1).").arg(compress));
        check(blocks[0].tryAcquire() == held, QStringLiteral("A block in use was moved."));
        check(allocator->count > 0, QStringLiteral("Blocks return into memory of their allocator."));
        blocks.clear();
        check(waitFor([&] {
                  const auto statistics = manager->statistics();
                  return statistics.residentBytes == 0 && statistics.scratchBytes == 0;
              }),
              QStringLiteral("Dropped blocks leave memory or drive space behind."));
        check(holds(*held, Bytes, 0, true), QStringLiteral("A held block outlives its cache entry."));
    }
}

void testWithoutDrive(const QString& directory) {
    MemoryTierManager::Settings settings = settingsFor(directory, 8 * Megabyte, 0.0);
    settings.spill = false;
    const auto manager = MemoryTierManager::create(settings);
    std::vector<TierBlock> blocks;
    while (manager->fits(Megabyte) && blocks.size() < 100) {
        blocks.push_back(manager->put(filled(Megabyte, 1, true), Megabyte, nullptr));
    }
    check(!manager->canSpill() && blocks.size() == 8 && manager->capacity() == 8 * Megabyte,
          QStringLiteral("Without a drive the budget is the limit."));
    // A full drive: everything stays readable.
    settings = settingsFor(directory, 8 * Megabyte, 0.0);
    settings.scratchBytes = 4 * Megabyte;
    const auto small = MemoryTierManager::create(settings);
    blocks.clear();
    for (std::uint32_t i = 0; i < 24; ++i) {
        blocks.push_back(small->put(filled(Megabyte, i, true), Megabyte, nullptr));
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(100));
    bool equal = true;
    for (std::uint32_t i = 0; i < 24; ++i) {
        const TierBlock::Data data = blocks[i].acquire();
        equal = equal && data && holds(*data, Megabyte, i, true);
    }
    check(equal && small->statistics().scratchBytes <= 4 * Megabyte, QStringLiteral("A full drive loses blocks."));
}

// Threads with caches of their own on one manager, dropping and reading at
// random while everything moves; how long tryAcquire() takes meanwhile.
void testThreads(const QString& directory) {
    const auto manager = MemoryTierManager::create(settingsFor(directory, 48 * Megabyte, 0.0));
    std::atomic<int> wrong{0};
    std::atomic<std::uint64_t> reads{0};
    std::vector<double> slowest(4, 0.0);
    std::vector<std::vector<double>> times(4);
    std::vector<std::thread> threads;
    for (std::uint32_t t = 0; t < 4; ++t) {
        threads.emplace_back([&, t] {
            std::mt19937 random(t);
            std::vector<std::pair<std::uint32_t, TierBlock>> blocks;
            const auto end = std::chrono::steady_clock::now() + std::chrono::milliseconds(2500);
            while (std::chrono::steady_clock::now() < end) {
                const std::uint32_t action = random() % 10;
                if (blocks.size() < 40 && action < 4) {
                    const std::uint32_t seed = random();
                    blocks.emplace_back(seed, manager->put(filled(Megabyte, seed, true), Megabyte, nullptr));
                } else if (!blocks.empty()) {
                    const std::size_t index = random() % blocks.size();
                    if (action == 4) {
                        blocks.erase(blocks.begin() + static_cast<std::ptrdiff_t>(index));
                        continue;
                    }
                    const auto start = std::chrono::steady_clock::now();
                    TierBlock::Data data = blocks[index].second.tryAcquire();
                    times[t].push_back(std::chrono::duration<double, std::micro>(std::chrono::steady_clock::now() - start).count());
                    if (!data && action < 8) {
                        data = blocks[index].second.acquire();
                        wrong += data ? 0 : 1;
                    }
                    if (data) {
                        wrong += holds(*data, Megabyte, blocks[index].first, true) ? 0 : 1;
                        ++reads;
                    }
                }
            }
        });
    }
    for (std::thread& thread : threads) {
        thread.join();
    }
    std::vector<double> all;
    for (const std::vector<double>& list : times) {
        all.insert(all.end(), list.begin(), list.end());
    }
    std::sort(all.begin(), all.end());
    const MemoryTierManager::Statistics statistics = manager->statistics();
    std::printf("4 threads: %llu reads, %llu blocks spilled, %llu loaded; tryAcquire median %.2f us, 99 %% %.2f us\n",
                static_cast<unsigned long long>(reads.load()), static_cast<unsigned long long>(statistics.spilled),
                static_cast<unsigned long long>(statistics.loaded), all[all.size() / 2], all[all.size() * 99 / 100]);
    check(wrong == 0, QStringLiteral("%1 blocks were lost or changed.").arg(wrong.load()));
    check(statistics.spilled > 0 && statistics.loaded > 0, QStringLiteral("Nothing moved."));
    check(all[all.size() * 99 / 100] < 200.0, QStringLiteral("Readers wait."));
    check(waitFor([&] { return manager->statistics().residentBytes == 0 && manager->statistics().scratchBytes == 0; }),
          QStringLiteral("Blocks are left after all threads ended."));
}

// A drive in memory that fails now and then: `plan` says of each transfer how.
class FaultyFile final : public ScratchFile {
public:
    enum Fault { None, Refused, Changed };
    using Plan = std::function<Fault(bool writing, int number)>;
    explicit FaultyFile(Plan plan) : plan_(std::move(plan)) {}
    void write(std::uint64_t offset, const void* data, std::size_t bytes, Done done) override {
        const Fault fault = plan_(true, writes_++);
        {
            const std::lock_guard<std::mutex> lock(mutex_);
            memory_.resize(std::max(memory_.size(), static_cast<std::size_t>(offset) + bytes));
            // What was refused leaves rubbish behind.
            fault == None ? std::memcpy(memory_.data() + offset, data, bytes) : std::memset(memory_.data() + offset, 0xAB, bytes);
        }
        done(fault == None);
    }
    void read(std::uint64_t offset, void* data, std::size_t bytes, Done done) override {
        const Fault fault = plan_(false, reads_++);
        const std::lock_guard<std::mutex> lock(mutex_);
        std::memcpy(data, memory_.data() + offset, bytes);
        if (fault == Changed) {
            static_cast<std::uint8_t*>(data)[bytes / 2] ^= 4;
        }
        done(fault != Refused);
    }

private:
    Plan plan_;
    std::atomic<int> writes_{0};
    std::atomic<int> reads_{0};
    std::mutex mutex_;
    std::vector<std::uint8_t> memory_;
};

// Transfers that fail are repeated and nothing is lost.
void testFaults() {
    struct Case {
        const char* name;
        double compressBelow;
        bool noise;
    };
    for (const Case& c : {Case{"raw", 0.0, true}, Case{"compressed", 1e18, false}}) {
        MemoryTierManager::Settings settings;
        settings.hostBytes = 16 * Megabyte;
        settings.compressBelow = c.compressBelow;
        const auto manager = MemoryTierManager::create(settings, std::make_unique<FaultyFile>([](bool writing, int number) {
            if (writing) {
                return number % 3 == 0 ? FaultyFile::Refused : FaultyFile::None;
            }
            return number % 3 == 0 ? FaultyFile::Refused : number % 3 == 1 ? FaultyFile::Changed : FaultyFile::None;
        }));
        std::vector<TierBlock> blocks;
        bool room = true;
        for (std::uint32_t i = 0; i < 48; ++i) {
            room = manager->waitForRoom(Megabyte) && room;
            blocks.push_back(manager->put(filled(Megabyte, i, c.noise), Megabyte, nullptr));
        }
        int wrong = 0;
        for (std::uint32_t i = 0; i < 48; ++i) {
            room = manager->waitForRoom(Megabyte) && room;
            const TierBlock::Data data = blocks[i].acquire();
            wrong += data && holds(*data, Megabyte, i, c.noise) ? 0 : 1;
        }
        const MemoryTierManager::Statistics statistics = manager->statistics();
        std::printf("faulty drive, %s: %llu spilled, %llu loaded, %llu transfers repeated\n", c.name, static_cast<unsigned long long>(statistics.spilled),
                    static_cast<unsigned long long>(statistics.loaded), static_cast<unsigned long long>(statistics.repeated));
        check(room && wrong == 0, QStringLiteral("%1 blocks were lost by failed transfers (%2).").arg(wrong).arg(QLatin1String(c.name)));
        check(statistics.repeated > 10 && manager->canSpill(), QStringLiteral("Failed transfers are repeated and the drive is kept."));
        check(statistics.peakBytes <= settings.hostBytes, QStringLiteral("The RAM stays within its budget while the drive fails."));
    }
    // One that never works is given up; the data stays, and nobody waits for ever.
    MemoryTierManager::Settings settings;
    settings.hostBytes = 8 * Megabyte;
    const auto manager = MemoryTierManager::create(settings, std::make_unique<FaultyFile>([](bool, int) { return FaultyFile::Refused; }));
    std::vector<TierBlock> blocks;
    for (std::uint32_t i = 0; i < 8; ++i) {
        blocks.push_back(manager->put(filled(Megabyte, i, true), Megabyte, nullptr));
    }
    check(!manager->waitForRoom(Megabyte) && !manager->canSpill(), QStringLiteral("A broken drive is given up."));
    bool kept = true;
    for (std::uint32_t i = 0; i < 8; ++i) {
        const TierBlock::Data data = blocks[i].tryAcquire();
        kept = kept && data && holds(*data, Megabyte, i, true);
    }
    check(kept, QStringLiteral("What a broken drive did not take is still in RAM."));
}

// The budget follows the memory that is free now.
void testFollowing() {
    MemoryTierManager::Settings settings;
    settings.hostShare = 0.2;
    settings.spill = false;
    const auto manager = MemoryTierManager::create(settings);
    const std::uint64_t before = manager->hostBudget();
    const std::size_t taken = static_cast<std::size_t>(std::min<std::uint64_t>(MemoryTierManager::freeHostMemory() / 4, std::uint64_t(3) << 30));
    bool less = false;
    {
        std::vector<std::uint8_t> other(taken, 1); // another program
        less = waitFor([&] { return manager->hostBudget() + taken / 10 < before; });
        std::printf("budget of the caches: %.0f MB, %.0f MB while others take %.0f MB\n", static_cast<double>(before) / 1e6, static_cast<double>(manager->hostBudget()) / 1e6,
                    static_cast<double>(taken) / 1e6);
    }
    check(less, QStringLiteral("The budget shrinks when others need memory."));
    const std::uint64_t least = manager->hostBudget();
    check(waitFor([&] { return manager->hostBudget() > least + taken / 20; }), QStringLiteral("The budget grows again."));

    // Nor does it grow over its limit, however much is free; what is over it moves to the drive.
    constexpr std::uint64_t Most = 16 * Megabyte;
    settings.spill = true;
    const auto limited = MemoryTierManager::create(settings);
    limited->holdBack(Most);
    std::vector<TierBlock> blocks;
    for (std::uint32_t i = 0; i < 48; ++i) {
        blocks.push_back(limited->put(filled(Megabyte, i, true), Megabyte, nullptr));
    }
    std::this_thread::sleep_for(std::chrono::milliseconds(2500)); // it has looked at the resources again
    check(limited->hostBudget() == Most && waitFor([&] { return limited->statistics().residentBytes <= Most; }),
          QStringLiteral("The budget stays under its limit."));
    bool kept = true;
    for (std::uint32_t i = 0; i < 48; ++i) {
        const TierBlock::Data data = blocks[i].acquire();
        kept = kept && data && holds(*data, Megabyte, i, true);
    }
    check(kept, QStringLiteral("A limited budget loses no block."));
    limited->holdBack(0);
    check(waitFor([&] { return limited->hostBudget() > 8 * Most; }), QStringLiteral("The budget grows again after the limit."));
}

} // namespace

// No memory for large blocks for a while: what is on the drive waits there and is not lost.
void testShortage(const QString& directory) {
    MemoryTierManager::Settings settings;
    settings.hostBytes = 8 * Megabyte;
    settings.scratchDirectory = directory;
    for (const double compressBelow : {0.0, 1e12}) {
        settings.compressBelow = compressBelow;
        const auto manager = MemoryTierManager::create(settings);
        std::vector<TierBlock> blocks;
        for (int i = 0; i < 16; ++i) {
            manager->waitForRoom(Megabyte);
            blocks.push_back(manager->put(filled(Megabyte, i, false), Megabyte, nullptr));
        }
        check(waitFor([&] { return manager->statistics().spilled >= 8; }), QStringLiteral("Nothing moved to the drive."));
        const std::uint64_t chunk = manager->chunkBytes();
        shortage = true;
        std::thread relief([] {
            std::this_thread::sleep_for(std::chrono::milliseconds(700));
            shortage = false;
        });
        const auto data = blocks[0].acquire();
        check(!shortage && data != nullptr && holds(*data, Megabyte, 0, false), QStringLiteral("A block waits for memory and comes back whole."));
        relief.join();
        check(chunk == MemoryTierManager::SmallestChunk && manager->chunkBytes() == chunk, QStringLiteral("A small budget has the smallest pieces."));
    }
}

// The pieces follow the budget, and get smaller with each shortage.
void testChunks() {
    MemoryTierManager::Settings settings;
    settings.hostBytes = 4096 * Megabyte;
    settings.spill = false;
    const auto manager = MemoryTierManager::create(settings);
    check(manager->chunkBytes() == MemoryTierManager::LargestChunk, QStringLiteral("Much RAM: large pieces."));
    manager->holdBack(1024 * Megabyte);
    check(manager->chunkBytes() == 32 * Megabyte, QStringLiteral("Less RAM: smaller ones."));
    std::uint64_t before = manager->chunkBytes();
    bool halves = true;
    for (int i = 0; i < 8; ++i) {
        manager->noteShortage();
        manager->noteShortage(); // the same one
        const std::uint64_t now = manager->chunkBytes();
        halves = halves && now == std::max<std::uint64_t>(before / 2, MemoryTierManager::SmallestChunk);
        before = now;
        std::this_thread::sleep_for(std::chrono::milliseconds(60));
    }
    check(halves && before == MemoryTierManager::SmallestChunk, QStringLiteral("Half as large after each shortage, to the smallest."));
    check(waitFor([&] { return manager->chunkBytes() > before; }, 40000), QStringLiteral("Larger again once there was none for a while."));
}

int main() {
    QTemporaryDir directory;
    testSpace();
    testFile(directory.path());
    testContents(directory.path());
    testWithoutDrive(directory.path());
    testThreads(directory.path());
    testFaults();
    testFollowing();
    testShortage(directory.path());
    testChunks();
    return fxtest::finish("memory_tier_tests");
}
