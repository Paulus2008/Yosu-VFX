#pragma once

#include "ParticleSolver.h"
#include "ParticleStore.h"

#include "backend/RenderCore/Liquid/Whitewater.h"

#include <functional>
#include <memory>
#include <vector>

// Steps of particles that do not fit on the GPU. A few lanes, each with room for a chunk,
// take turns: one is filled by the transfer queue while the next computes and a third is
// copied back, so what it needs on the GPU is the same for a million or a billion
// particles. What comes out is what ParticleSolver gives with all of them at once, bit by
// bit. Waits for the GPU and the drive: for threads that bake or export, never the
// interface.
class ParticlePager final {
public:
    struct Budget {
        std::uint64_t deviceBytes = 0;             // of all lanes; 0: DefaultLanes, fewer while the GPU has little left
        std::shared_ptr<MemoryTierManager> memory; // null: the one all caches share
    };
    struct Statistics {
        std::uint64_t deviceBytes = 0; // of the lanes, now and at most
        std::uint64_t chunks = 0;      // gone through
        std::uint64_t moved = 0;       // bytes between RAM and GPU
        double waited = 0.0;           // seconds for the drive and for room in RAM
    };
    static constexpr std::size_t DefaultLanes = 4;

    ParticlePager(SceneGpu& gpu, ParticleSolver& solver, VulkanContext::Queue queue);
    ~ParticlePager();
    ParticlePager(const ParticlePager&) = delete;
    ParticlePager& operator=(const ParticlePager&) = delete;

    void setBudget(const Budget& budget);
    std::shared_ptr<ParticleStore> create(const std::vector<std::int32_t>& capacities);

    // A frame of all systems. The images of the volumes are in GENERAL; everything recorded for
    // them before was submitted to the same queue.
    struct Frame {
        const SimulationStep& step;
        const std::vector<ComputeBinding>& tables;
        const ParticleSolver::Pictures& pictures;
        const std::vector<VolumeState>& volumes;
        VolumeBricks& bricks;
        VkBuffer born = VK_NULL_HANDLE; // counters by system
        VkImageView blank = VK_NULL_HANDLE;
        std::uint64_t number = 0; // of the renderer
        double seconds = 0.0;
        double length = 0.0;
        int parts = 1;
        Whitewater* whitewater = nullptr; // set: spray, foam and bubbles of `liquid`, which rests meanwhile
        const LiquidState* liquid = nullptr;
        std::int32_t simulated = 0; // steps before this one
    };
    bool advance(const Frame& frame, std::vector<ParticleSystem>* systems, ParticleStore* store, QString* error);

    // Every chunk in order on the GPU, to read. `visit` records.
    using Visit = std::function<bool(const ComputeRecording& to, VkBuffer words, std::size_t system, const ParticleSolver::Window& window, std::uint32_t first,
                                     std::uint32_t count, QString* error)>;
    // `pages`: of a store or a file, by the blocks of `systems`; `wanted`: which of these.
    bool visit(const ParticlePages& pages, const std::vector<ParticleSystem>& systems, const std::vector<bool>& wanted, VkImageView blank, std::uint64_t number,
               const Visit& visit, QString* error);

    // Gives the lanes back.
    void release();
    std::uint64_t lastUsed() const noexcept { return number_; } // frame of the renderer
    const Budget& budget() const noexcept { return budget_; }
    const Statistics& statistics() const noexcept { return statistics_; }

private:
    struct Page { // a chunk for a lane
        std::size_t system = 0;
        std::int32_t chunk = 0;
        bool saves = false; // back into the store
        int space = 0;      // of the lane
        std::size_t bytes = 0;
        TierBlock::Data data; // set: it was read already
    };
    struct Lane;
    using Record = std::function<bool(const ComputeRecording&, Lane&, QString*)>;

    bool ensure(std::size_t lanes, bool wide, QString* error);
    void dropLanes(std::size_t from);
    // The next lane, done with what it did.
    Lane* next(QString* error);
    bool start(Lane& lane, std::vector<Page> pages, const Record& record, QString* error);
    bool finish(Lane& lane, QString* error);
    bool finishAll(QString* error);
    TierBlock::Data hostBlock(std::size_t bytes, QString* error);
    TierBlock::Data load(const TierBlock& chunk, std::size_t bytes, QString* error);

    SceneGpu& gpu_;
    ParticleSolver& solver_;
    VulkanContext::Queue queue_;
    Budget budget_;
    void prepareMemory();
    std::shared_ptr<MemoryTierManager> memory_;
    std::shared_ptr<VulkanHostFramePool> pool_;
    std::vector<std::unique_ptr<Lane>> lanes_;
    std::size_t turn_ = 0;
    ParticleStore* store_ = nullptr; // of the sweep under way
    VkImageView blank_ = VK_NULL_HANDLE;
    std::uint64_t number_ = 0;
    VkCommandPool compute_ = VK_NULL_HANDLE;
    VkCommandPool transfer_ = VK_NULL_HANDLE;
    Statistics statistics_;
};
