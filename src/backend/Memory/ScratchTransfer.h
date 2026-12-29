#pragma once

#include "ScratchFile.h"

#include <atomic>

struct ScratchFile::Transfer {
    Transfer(std::size_t pieces, Done done) : open(pieces), done(std::move(done)) {}

    // A piece has ended; deletes the transfer with the last one.
    void finish(bool succeeded) {
        if (!succeeded) {
            failed.store(true, std::memory_order_relaxed);
        }
        if (open.fetch_sub(1, std::memory_order_acq_rel) == 1) {
            done(!failed.load(std::memory_order_relaxed));
            delete this;
        }
    }

    std::atomic<std::size_t> open;
    std::atomic<bool> failed{false};
    Done done;
};
