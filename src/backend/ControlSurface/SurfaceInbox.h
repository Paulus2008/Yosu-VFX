#pragma once

#include "SurfaceControls.h"
#include "backend/Concurrency/SpscRing.h"

#include <atomic>
#include <functional>
#include <memory>
#include <vector>

// Events of one device on their way to the GUI thread. An encoder reports up to a
// thousand times a second: the GUI is called once for all that came until it looks,
// and neighbouring turns of a control are one.
class SurfaceInbox final {
public:
    // `wake`: from the device's thread, once until the next take().
    explicit SurfaceInbox(std::function<void()> wake) : wake_(std::move(wake)) {}

    // The device's thread. Lost if a thousand are waiting: the GUI hangs then.
    void put(const SurfaceEvent& event) {
        ring_.write(&event, 1);
        if (!awake_.exchange(true, std::memory_order_acq_rel)) {
            wake_();
        }
    }

    // GUI thread, in their order.
    std::vector<SurfaceEvent> take();

private:
    SpscRing<SurfaceEvent> ring_{1024};
    std::atomic<bool> awake_{false};
    std::function<void()> wake_;
};
