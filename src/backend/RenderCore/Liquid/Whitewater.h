#pragma once

#include "LiquidState.h"

#include "backend/RenderCore/Compute/ComputePrograms.h"
#include "backend/Simulation/SimulationStep.h"

#include <cstdint>
#include <vector>

// Spray, foam and bubbles as compute passes (Shaders/liquid_whitewater.comp): what is born
// of a liquid in a part of a step, and what drives those that are there. ParticleSolver
// moves them on, with the forces and obstacles of their system. Particles that do not lie
// on the GPU as a whole take the passes chunk by chunk (ParticlePager), with the same bits.
// Only records.
class Whitewater final {
public:
    struct Moment {
        std::int32_t serial = 0; // of the part of a step, for what is random
        float dt = 0.0F;
    };
    // What of the system SimulationStep::Liquid::whitewater is in the buffer.
    struct Window {
        std::uint32_t base = 0;  // its first word, though not all of it may be there
        std::int32_t chunk = -1; // -1: all of it
    };
    struct Bound {
        VkDescriptorSet set = VK_NULL_HANDLE;
        const SimulationStep* step = nullptr;
        const LiquidState* liquid = nullptr;
    };

    explicit Whitewater(SceneGpu& gpu);
    ~Whitewater(); // the device is idle

    // `words`: particles; `born`: counters by system.
    bool bind(const ComputeRecording& to, const SimulationStep& step, const std::vector<ComputeBinding>& tables, const LiquidState& liquid, VkBuffer words, VkBuffer born,
              Bound* bound, QString* error);
    // One after the other, a barrier() before each.
    void count(VkCommandBuffer command, const Bound& bound, const Moment& now); // how many are born, and where: once
    void place(VkCommandBuffer command, const Bound& bound, const Moment& now, const Window& window);
    void drive(VkCommandBuffer command, const Bound& bound, const Moment& now, const Window& window);
    // After count(): how many are born, and the number of the first.
    VkBuffer numbers() const noexcept { return offsets_.buffer; }
    void dropScratch(std::uint64_t frame);

private:
    enum Program : std::size_t { Count, Sum, Place, Drive, Programs };
    struct Push;

    Push pushOf(const Bound& bound, const Moment& now, const Window& window) const;

    SceneGpu& gpu_;
    ComputePrograms programs_;
    GpuBuffer offsets_;
    std::uint64_t used_ = 0; // last frame
};
