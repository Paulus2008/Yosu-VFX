#pragma once

#include "SurfaceControls.h"

#include <functional>

// A connected control surface.
class SurfaceDevice {
public:
    // From any thread, but always the same one per device; must not wait.
    using EventHandler = std::function<void(const SurfaceEvent&)>;

    virtual ~SurfaceDevice() = default;
    virtual QString name() const = 0;
    // For the user: connected, waiting, why not.
    virtual QString status() const = 0;
    // GUI thread, a few times a second: sends what changed since the last call.
    virtual void show(const SurfaceState& state) = 0;
};
