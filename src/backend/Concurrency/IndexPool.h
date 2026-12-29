#pragma once

#include "WakeSignal.h"

#include <atomic>
#include <cstdint>

// Up to 64 reusable things by index, free ones as bits of one atomic word.
// One thread acquires; any thread, codec workers included, releases without
// a lock.
class IndexPool final {
public:
    static constexpr int Maximum = 64;

    // Frees `count` indices. Only while nobody else uses the pool.
    void reset(int count) {
        closed_.store(false, std::memory_order_relaxed);
        free_.store(count >= Maximum ? ~std::uint64_t{0} : (std::uint64_t{1} << count) - 1,
                    std::memory_order_release);
    }
    // The lowest free index; waits for one. -1 after close().
    int acquire() {
        for (;;) {
            if (closed_.load(std::memory_order_acquire)) {
                return -1;
            }
            std::uint64_t bits = free_.load(std::memory_order_acquire);
            while (bits != 0) {
                if (free_.compare_exchange_weak(bits, bits & (bits - 1), std::memory_order_acq_rel)) {
                    return lowest(bits);
                }
            }
            released_.wait(1000);
        }
    }
    void release(int index) noexcept {
        free_.fetch_or(std::uint64_t{1} << index, std::memory_order_acq_rel);
        released_.notify();
    }
    // Any thread: acquire() returns -1 from now on.
    void close() noexcept {
        closed_.store(true, std::memory_order_release);
        released_.notify();
    }

private:
    static int lowest(std::uint64_t bits) noexcept {
        int index = 0;
        while ((bits & 1) == 0) {
            bits >>= 1;
            ++index;
        }
        return index;
    }

    std::atomic<std::uint64_t> free_{0};
    std::atomic<bool> closed_{false};
    WakeSignal released_;
};
