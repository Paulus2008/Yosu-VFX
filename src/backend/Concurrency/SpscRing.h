#pragma once

#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <type_traits>

// A bounded ring of plain values for one writing and one reading thread, of
// which one may be the audio thread: both sides return at once, nothing is
// allocated after the constructor. What does not fit is not written; the
// writer sees how much it was. (Stages that wait for each other: StageQueue.)
template <typename T>
class SpscRing final {
    static_assert(std::is_trivially_copyable_v<T>);
    static_assert(std::atomic<std::uint64_t>::is_always_lock_free);

public:
    // At least `capacity` entries, rounded up to a power of two.
    explicit SpscRing(std::size_t capacity) {
        std::size_t size = 1;
        while (size < capacity) {
            size *= 2;
        }
        slots_ = std::make_unique<T[]>(size);
        mask_ = size - 1;
    }
    SpscRing(const SpscRing&) = delete;
    SpscRing& operator=(const SpscRing&) = delete;

    std::size_t capacity() const noexcept { return mask_ + 1; }
    // Entries to read; exact for the reader, a lower bound for others.
    std::size_t size() const noexcept {
        const std::uint64_t head = head_.load(std::memory_order_acquire);
        return static_cast<std::size_t>(tail_.load(std::memory_order_acquire) - head);
    }

    // Writer. Returns how many of `count` were taken: the first ones.
    std::size_t write(const T* items, std::size_t count) noexcept {
        const std::uint64_t tail = tail_.load(std::memory_order_relaxed);
        const auto used = static_cast<std::size_t>(tail - head_.load(std::memory_order_acquire));
        count = std::min(count, capacity() - used);
        const std::size_t at = static_cast<std::size_t>(tail) & mask_;
        const std::size_t first = std::min(count, capacity() - at);
        std::copy_n(items, first, slots_.get() + at);
        std::copy_n(items + first, count - first, slots_.get());
        tail_.store(tail + count, std::memory_order_release);
        return count;
    }
    bool push(const T& item) noexcept { return write(&item, 1) == 1; }

    // Reader. Returns how many were there, at most `count`.
    std::size_t read(T* items, std::size_t count) noexcept {
        const std::uint64_t head = head_.load(std::memory_order_relaxed);
        count = std::min(count, static_cast<std::size_t>(tail_.load(std::memory_order_acquire) - head));
        const std::size_t at = static_cast<std::size_t>(head) & mask_;
        const std::size_t first = std::min(count, capacity() - at);
        std::copy_n(slots_.get() + at, first, items);
        std::copy_n(slots_.get(), count - first, items + first);
        head_.store(head + count, std::memory_order_release);
        return count;
    }
    bool pop(T* item) noexcept { return read(item, 1) == 1; }
    // Reader: drops the oldest `count`.
    void skip(std::size_t count) noexcept {
        const std::uint64_t head = head_.load(std::memory_order_relaxed);
        const auto there = static_cast<std::size_t>(tail_.load(std::memory_order_acquire) - head);
        head_.store(head + std::min(count, there), std::memory_order_release);
    }

private:
    std::unique_ptr<T[]> slots_;
    std::size_t mask_ = 0;
    alignas(64) std::atomic<std::uint64_t> head_{0}; // written by the reader
    alignas(64) std::atomic<std::uint64_t> tail_{0}; // written by the writer
};
