#pragma once

#include "RigidFlow.h"
#include "RigidScene.h"

#include "backend/Memory/MemoryTierManager.h"
#include "backend/Simulation/SimulationStore.h"

#include <QString>

#include <condition_variable>
#include <functional>
#include <list>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

// The rigid bodies of simulations at any step: from a bake, else solved from the start
// on and kept, so going back costs nothing. Large frames lie with the caches in RAM and
// on the scratch drive (MemoryTierManager). Any thread.
//
// Bodies that something flows round (isTwoWay) need the GPU between two steps: whoever
// asks for them says how to get there. Only the way back, solved(), must do without.
class RigidSolver final : public BodyExchange {
public:
    // Brings what flows to `step` and feeds it on the way; false: it failed, or is no longer
    // wanted as `goesOn` says. No lock of this is held.
    using Advance = std::function<bool(const SimulationRecipe& recipe, std::int32_t step, const std::function<bool()>& goesOn)>;

    // `assets` and `bakes` outlive this.
    RigidSolver(SceneAssetCache& assets, SimulationStore& bakes);
    ~RigidSolver() override;
    RigidSolver(const RigidSolver&) = delete;
    RigidSolver& operator=(const RigidSolver&) = delete;

    void setImport(const SceneImportOptions& import); // what was solved is forgotten if it changed

    // At `step`; null: the recipe has no solver for them. Solves what is missing first
    // (render threads).
    RigidFrameHandle frame(const SimulationRecipe& recipe, std::int32_t step, const Advance& advance);
    // The same without waiting: false while a thread of its own is on the way there.
    bool tryFrame(const SimulationRecipe& recipe, std::int32_t step, Advance advance, RigidFrameHandle* out);

    RigidFrameHandle solved(const SimulationRecipe& recipe, std::int32_t step) override;
    void feed(const SimulationRecipe& recipe, std::int32_t step, std::vector<RigidFlow> flows) override;
    void forget(const SimulationRecipe& recipe) override;

    QString takeError();

private:
    static constexpr std::size_t KeptRuns = 3; // that nobody has asked for of late
    // Pictures ask for all their simulations in turn: what was used within so many changes from
    // one to another is still needed.
    static constexpr std::uint64_t Late = 32;
    static constexpr std::size_t LargeFrame = std::size_t(256) << 10; // bytes
    struct Stored {
        RigidFrameHandle frame; // or
        std::shared_ptr<const RigidLayout> layout;
        std::size_t motions = 0;
        std::size_t events = 0;
        std::size_t yields = 0;
        TierBlock block;
    };
    struct Run {
        std::uint64_t key = 0;
        std::uint64_t used = 0; // `changes_` then
        bool baked = false;
        std::mutex solving; // held while its world moves
        std::unique_ptr<RigidScene> scene;
        std::unique_ptr<RigidWorld> world;
        bool empty = false; // nothing falls
        bool twoWay = false;
        std::vector<RigidFlow> flows; // two-way: round the bodies of `flowStep`, the last one solved
        std::int32_t flowStep = -1;
        std::mutex mutex; // of the frames
        std::vector<Stored> frames; // by step
        std::int32_t bakedStep = -1;
        RigidFrameHandle bakedFrame; // the last one read
    };
    std::shared_ptr<Run> runOf(const SimulationRecipe& recipe);
    // False: it has to be solved, or without `wait` comes from the drive just now.
    bool find(Run& run, std::int32_t step, RigidFrameHandle* out, bool wait);
    // Null: what flows has to come first.
    RigidFrameHandle solve(Run& run, const SimulationRecipe& recipe, std::int32_t step);
    RigidFrameHandle reached(Run& run, const SimulationRecipe& recipe, std::int32_t step, const Advance& advance, const std::function<bool()>& goesOn);
    void store(Run& run, RigidFrame frame);
    void work();

    SceneAssetCache& assets_;
    SimulationStore& bakes_;
    std::shared_ptr<MemoryTierManager> memory_;
    mutable std::mutex mutex_; // of the rest
    SceneImportOptions import_;
    std::list<std::shared_ptr<Run>> runs_; // last used in front
    std::uint64_t changes_ = 0;            // of the one in front
    QString error_;
    // What tryFrame() asked for last.
    std::shared_ptr<const SimulationRecipe> wanted_;
    std::int32_t wantedStep_ = 0;
    Advance wantedBy_;
    std::condition_variable wake_;
    bool stop_ = false;
    std::thread worker_;
};
