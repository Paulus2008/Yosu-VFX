#include "PacedDevice.h"

#include "backend/Concurrency/FramePacer.h"

void PacedDevice::run(const OutputFormat& format, Callbacks callbacks) {
    stop();
    running_.store(true, std::memory_order_relaxed);
    thread_ = std::thread([this, rate = format.rate, callbacks = std::move(callbacks)] {
        FramePacer pacer(rate.num, rate.den);
        while (running_.load(std::memory_order_relaxed)) {
            if (const std::int64_t missed = pacer.wait(); missed > 0 && callbacks.late) {
                callbacks.late(missed);
            }
            deliver(callbacks.next());
        }
    });
}

void PacedDevice::stop() {
    running_.store(false, std::memory_order_relaxed);
    if (thread_.joinable()) {
        thread_.join();
    }
}
