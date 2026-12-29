#pragma once

#include "WakeSignal.h"

#include <atomic>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <utility>

// The hand-over between two pipeline stages: a bounded ring for one producer
// and one consumer thread. push() and pop() exchange two atomic counters, no
// lock; a thread sleeps (WakeSignal) only while the ring is full or empty.
// The fixed capacity bounds the memory between the stages.
template <typename T>
class StageQueue final {
public:
    explicit StageQueue(std::size_t capacity) : slots_(std::make_unique<T[]>(capacity)), capacity_(capacity) {}
    StageQueue(const StageQueue&) = delete;
    StageQueue& operator=(const StageQueue&) = delete;

    // Producer. Waits while the ring is full; false after abort().
    bool push(T&& item) {
        const std::uint64_t tail = tail_.load(std::memory_order_relaxed);
        if (!waitUntil(room_, producerWaitNs_, [&] { return tail - head_.load(std::memory_order_acquire) < capacity_; })) {
            return false;
        }
        slots_[tail % capacity_] = std::move(item);
        tail_.store(tail + 1, std::memory_order_release);
        items_.notify();
        return true;
    }
    // Producer: nothing follows; the consumer still gets what is queued.
    void close() {
        closed_.store(true, std::memory_order_release);
        items_.notify();
    }
    // Consumer. Waits while the ring is empty; false once it is closed and
    // empty, or after abort().
    bool pop(T* item) {
        const std::uint64_t head = head_.load(std::memory_order_relaxed);
        const auto filled = [&] { return tail_.load(std::memory_order_acquire) != head; };
        if (!waitUntil(items_, consumerWaitNs_, [&] { return filled() || closed_.load(std::memory_order_acquire); }) ||
            !filled()) {
            return false;
        }
        T& slot = slots_[head % capacity_];
        *item = std::move(slot);
        slot = T{}; // nothing it refers to stays alive in the ring
        head_.store(head + 1, std::memory_order_release);
        room_.notify();
        return true;
    }
    // Any thread: both sides return false from now on.
    void abort() {
        aborted_.store(true, std::memory_order_release);
        items_.notify();
        room_.notify();
    }

    // Time either side spent asleep: which stage holds up the other.
    std::int64_t producerWaitNs() const noexcept { return producerWaitNs_.load(std::memory_order_relaxed); }
    std::int64_t consumerWaitNs() const noexcept { return consumerWaitNs_.load(std::memory_order_relaxed); }

private:
    template <typename Ready>
    bool waitUntil(WakeSignal& signal, std::atomic<std::int64_t>& waited, const Ready& ready) {
        if (aborted_.load(std::memory_order_acquire)) {
            return false;
        }
        if (ready()) {
            return true;
        }
        const auto start = std::chrono::steady_clock::now();
        while (!ready() && !aborted_.load(std::memory_order_acquire)) {
            signal.wait(1000);
        }
        waited.fetch_add(std::chrono::duration_cast<std::chrono::nanoseconds>(
                             std::chrono::steady_clock::now() - start).count(),
                         std::memory_order_relaxed);
        return !aborted_.load(std::memory_order_acquire);
    }

    const std::unique_ptr<T[]> slots_;
    const std::size_t capacity_;
    alignas(64) std::atomic<std::uint64_t> head_{0}; // written by the consumer
    alignas(64) std::atomic<std::uint64_t> tail_{0}; // written by the producer
    alignas(64) std::atomic<bool> closed_{false};
    std::atomic<bool> aborted_{false};
    std::atomic<std::int64_t> producerWaitNs_{0};
    std::atomic<std::int64_t> consumerWaitNs_{0};
    WakeSignal items_;
    WakeSignal room_;
};
