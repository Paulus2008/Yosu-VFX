#pragma once

#include "backend/Time/RationalTime.h"

#include <QString>
#include <QStringList>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <vector>

// What is stored of a container: the steps of a Simulation Subnet, or the pictures of a
// VFX Subnet (Effects/Stack/SubnetGraph.h).
struct ContainerBake {
    std::uint64_t identity = 0;
    std::int32_t last = -1; // steps 0..last
    QString owner;          // whose: a newer bake of the same one replaces it,
    bool locked = false;    // unless it is locked: something is frozen with it
    std::uint64_t bytes = 0;
    bool bodies = false;    // it has rigid bodies
    // Of a VFX Subnet: EXR files, one a frame and output, numbered by the frame of the
    // source from `first` on.
    struct Pictures {
        int slot = 0;       // which output
        bool deep = false;  // samples
        QStringList layers; // beside the picture
    };
    std::vector<Pictures> pictures{};
    std::int64_t first = 0;

    explicit operator bool() const noexcept { return last >= 0; }
    bool shows(std::int64_t frame) const noexcept { return frame >= first && frame <= first + last; }
};

// Where compiled graphs look for the pictures of a VFX Subnet. The graph needs no more of
// the store than this; without one every container is rendered.
class ContainerBakes {
public:
    virtual ~ContainerBakes() = default;
    // A bake that is whole; else an empty one. Thread-safe.
    virtual ContainerBake find(std::uint64_t identity) const = 0;
    // The pictures of output `slot` as an address (ImageIO/MediaAddress.h).
    virtual QString pictureAddress(const ContainerBake& bake, int slot, const FrameRate& rate) const = 0;

    static const ContainerBakes* current() noexcept { return current_.load(std::memory_order_acquire); }
    static void use(const ContainerBakes* bakes) noexcept { current_.store(bakes, std::memory_order_release); }

private:
    inline static std::atomic<const ContainerBakes*> current_{nullptr};
};
