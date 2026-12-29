#pragma once

#include "SimulationStore.h"

#include <chrono>
#include <future>
#include <memory>
#include <vector>

// The frames of bakes as they are played: while one is shown the next two are read by
// threads of their own, so playing does not wait for the drive. One thread asks.
class BakedFrames final {
public:
    explicit BakedFrames(const SimulationStore& store) : store_(store) {}

    // Null: `error`. `preview`: a share is enough of a frame that is too large.
    std::shared_ptr<const SimulationFrame> frame(std::uint64_t identity, std::int32_t step, bool preview, QString* error);
    std::uint64_t ready() const noexcept { return ready_; } // that were there when asked for

private:
    static constexpr std::int32_t Ahead = 2;
    struct Read {
        std::shared_ptr<const SimulationFrame> frame;
        QString error;
    };
    struct Entry {
        std::uint64_t identity = 0;
        std::int32_t step = 0;
        bool preview = false;
        std::shared_future<Read> read;
        bool isDone() const { return read.wait_for(std::chrono::seconds(0)) == std::future_status::ready; }
    };
    Entry& ask(std::uint64_t identity, std::int32_t step, bool preview);

    const SimulationStore& store_;
    std::vector<Entry> entries_;
    std::uint64_t revision_ = 0; // of the store
    std::uint64_t ready_ = 0;
    std::int32_t last_ = -1; // step asked for before
};
