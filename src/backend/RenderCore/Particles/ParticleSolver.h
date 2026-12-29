#pragma once

#include "backend/RenderCore/Compute/ComputePrograms.h"
#include "backend/RenderCore/Volumes/VolumeBricks.h"
#include "backend/Simulation/ParticleChunk.h"
#include "backend/Simulation/SimulationStep.h"

#include <array>
#include <cstdint>
#include <vector>

// A system of particles as the CPU knows it.
struct ParticleSystem {
    std::uint32_t base = 0; // its first word (Shaders/Simulation/chunks.glsl)
    std::int32_t capacity = 0;
    std::uint32_t born = 0;
    double owed = 0.0;    // the part of a particle that is still to come
    bool spawned = false; // of the particles of another one: how many, only the GPU knows
    std::int32_t used() const noexcept {
        return !spawned && born < static_cast<std::uint32_t>(capacity) ? static_cast<std::int32_t>(born) : capacity;
    }
};

// Steps of particles as compute passes (Shaders/particles.comp, particle_inject.comp).
// Every pass takes a window: the places of a system that are in the buffer, all of them
// or a chunk, with the same result. Only records.
class ParticleSolver final {
public:
    struct Window {
        std::uint32_t base = 0; // of the system, though not all of it may be there
        std::uint32_t low = 0;  // places
        std::uint32_t high = 0;
        std::uint32_t traced = 0; // where the ways of place 0 are
    };
    // A part of a frame, and what is born in it.
    struct Moment {
        float dt = 0, time = 0, before = 0, after = 0, frame = 0;
        struct Births {
            std::uint32_t born = 0; // number of the first
            std::int32_t count = 0;
        };
        std::vector<Births> births; // by system
    };
    // Also counts the births.
    static Moment next(const SimulationStep& step, double seconds, double frame, int part, int parts, std::vector<ParticleSystem>* systems);

    // By the picture rows of the moment, ready to be read; null = missing.
    using Pictures = std::vector<SceneDescriptors::Picture>;
    // What a step reads and writes besides the tables.
    struct Memory {
        VkBuffer words = VK_NULL_HANDLE;
        VkBuffer born = VK_NULL_HANDLE; // counters by system
        const std::vector<VolumeState>* volumes = nullptr; // whose flow takes them along
        VkBuffer ways = VK_NULL_HANDLE; // 32 bytes a place of the traced
        std::vector<ComputeBinding> offsets; // of the children, by system
    };
    // A step with everything it needs bound.
    struct Bound {
        const SimulationStep* step = nullptr;
        std::vector<VkDescriptorSet> sets;
    };

    explicit ParticleSolver(SceneGpu& gpu);
    ~ParticleSolver(); // the device is idle

    bool bind(const ComputeRecording& to, const SimulationStep& step, const std::vector<ComputeBinding>& tables, const Pictures& pictures, const Memory& memory,
              Bound* out, QString* error);

    // The passes. `first`, `count`: places. A barrier belongs between those that build
    // on each other: clear, gather, emit; move the parents; count, sum, place; move.
    void clearCrowds(VkCommandBuffer command, const Bound& bound) const;
    void gather(VkCommandBuffer command, const Bound& bound, const Moment& now, std::size_t system, const Window& window, std::uint32_t first, std::uint32_t count);
    void emitNew(VkCommandBuffer command, const Bound& bound, const Moment& now, std::size_t system, const Window& window);
    void move(VkCommandBuffer command, const Bound& bound, const Moment& now, std::size_t system, const Window& window, std::uint32_t first, std::uint32_t count);
    // Of the children the parents in [first, first + count) have.
    void count(VkCommandBuffer command, const Bound& bound, const Moment& now, std::size_t system, const Window& parents, std::uint32_t first, std::uint32_t count);
    void sum(VkCommandBuffer command, const Bound& bound, const Moment& now, std::size_t system, std::uint32_t count);
    void place(VkCommandBuffer command, const Bound& bound, const Moment& now, std::size_t system, const Window& children, const Window& parents, std::uint32_t first,
               std::uint32_t count);

    // Children after their parents.
    static std::vector<int> levelsOf(const SimulationStep& step);
    static bool hasCrowds(const SimulationStep& step) { return step.crowds > 0; }
    static VkDeviceSize offsetsBytes(std::int32_t parents); // for so many at once

    // Particles into a volume, as far as they moved in the last `dt`: clearGathered, then
    // for every part of the system mark, an update of the bricks and splat, then pour.
    // `room`: injections that go on at once have one each.
    struct Injecting {
        const SimulationStep::Injection* injection = nullptr;
        const VolumeState* volume = nullptr;
        std::size_t room = 0;
        VkDescriptorSet set = VK_NULL_HANDLE;
    };
    // `marks`: of VolumeBricks.
    bool bindInjection(const ComputeRecording& to, VkBuffer words, VkBuffer ways, VkBuffer marks, Injecting* injecting, QString* error);
    void clearGathered(VkCommandBuffer command, const Injecting& injecting) const;
    void mark(VkCommandBuffer command, const Injecting& injecting, float dt, const Window& window, std::int32_t capacity, std::uint32_t first, std::uint32_t count);
    void splat(VkCommandBuffer command, const Injecting& injecting, float dt, const Window& window, std::int32_t capacity, std::uint32_t first, std::uint32_t count);
    void pour(VkCommandBuffer command, const Injecting& injecting, float dt);

    // Buffers only the steps need, unused since `frame`.
    void dropScratch(std::uint64_t frame);

private:
    enum Program : std::size_t { Move, Emit, Count, Sum, Place, Gather, Mark, Splat, Pour };
    struct Push;
    struct TransferPush;
    Push pushOf(const Bound& bound, const Moment& now, std::size_t system, const Window& window) const;
    void run(VkCommandBuffer command, Program program, const Bound& bound, std::size_t system, const Push& push, std::uint32_t over);
    void transfer(VkCommandBuffer command, Program program, const Injecting& injecting, float dt, const Window& window, std::int32_t capacity, std::uint32_t first,
                  std::uint32_t count);
    static TransferPush transferOf(const Injecting& injecting, float dt);

    SceneGpu& gpu_;
    ComputePrograms programs_;
    VkSampler smooth_ = VK_NULL_HANDLE;
    GpuImage none_;       // a volume of one cell, for particles without one
    GpuBuffer crowds_;    // tables of neighbours
    std::int32_t crowdCells_ = 0;
    std::vector<GpuBuffer> gathered_; // what particles give the bricks of a volume
    std::uint64_t used_ = 0; // last frame
};
