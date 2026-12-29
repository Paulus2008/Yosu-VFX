#pragma once

#include "BodyProbe.h"
#include "SimulationSolver.h"

#include "backend/RenderCore/Scene3D/SceneTextureCache.h"

#include "backend/Memory/MemoryTierManager.h"
#include "backend/RenderCore/Frames/VulkanHostFramePool.h"
#include "backend/Simulation/Rigid/RigidFrame.h"
#include "backend/Simulation/SimulationMeshes.h"
#include "backend/Simulation/SimulationFrame.h"

#include <algorithm>
#include <functional>
#include <list>
#include <memory>
#include <vector>

// Where the steps of a simulation come from (SceneFrameSource). Asked with the lock
// of the renderer held.
class SimulationSource {
public:
    virtual ~SimulationSource() = default;
    // What takes the simulation from `step` - 1 to `step`, and the empty one before.
    virtual SimulationStep step(const SimulationRecipe& recipe, std::int32_t step) = 0;
    virtual SimulationSolver::Grids grids(const SimulationRecipe& recipe) = 0;
    // The frame as it was baked; null: it is not.
    virtual std::shared_ptr<const SimulationFrame> baked(const SimulationRecipe& recipe) = 0;
    // Its rigid bodies at the step it shows (SceneMoments::bodies); null: it has none.
    // False: still being solved, never if `waits`. `pictures`: by the picture rows of the scene.
    virtual bool bodies(const SimulationRecipe& recipe, const std::vector<ScenePicture>& pictures, bool waits, RigidFrameHandle* out) = 0;
    // Who solves the bodies of a simulation that pushes them (isTwoWay); null: none does.
    virtual BodyExchange* exchange(const SimulationRecipe& recipe) = 0;
    // Its meshes (SimulationMoment::hasMeshes), the same way (SceneMoments::meshes); until
    // they are there the last ones.
    virtual bool meshes(const SimulationRecipe& recipe, const std::vector<ScenePicture>& pictures, bool waits, SimulationMeshesHandle* out) = 0;
};

// The states of the simulations: on the GPU of each the one shown last, and every so
// many steps one to start from again, so going back does not mean starting over. Those
// lie in the RAM the caches share, and on the scratch drive once that is full
// (MemoryTierManager), so a long simulation of a large grid does not have to fit on the
// GPU. Baked frames are loaded instead. It records through the renderer, a few steps a
// submission, and never waits for the GPU but for paged particles (SimulationSolver) and
// for what it does to rigid bodies nobody has solved yet (BodyProbe).
class SimulationStates final {
public:
    // Runs `record` in a submission of its own, `waits`: until that is done; has called
    // clear() if it failed.
    using Submit = std::function<bool(const std::function<bool(const SimulationSolver::Recording&, QString*)>& record, bool waits, QString* error)>;
    // The pictures of the step, ready to be read in this recording.
    using PicturesOf = std::function<bool(const SimulationSolver::Recording&, SimulationSolver::Pictures*, QString*)>;

    // States outside of the GPU are kept in pieces of about `chunk` bytes, 0: as the caches
    // like them now (MemoryTierManager::chunkBytes()).
    SimulationStates(SceneGpu& gpu, SimulationSolver& solver, std::uint64_t chunk = 0) : gpu_(gpu), solver_(solver), probe_(gpu), chunk_(chunk) {}
    ~SimulationStates();

    // A render begins: what prepare() gives from here on stays until the next one.
    void begin() { ++call_; }
    // This render has copies of what it asked for so far: that may leave the GPU (release(), trim()).
    void letGo();
    // The state `recipe` wants; null with an error, or without one before its start.
    // `bakes`: look for one.
    const SimulationState* prepare(const SimulationRecipe& recipe, SimulationSource& source, const PicturesOf& pictures, bool bakes,
                                   const Submit& submit, QString* error);
    // The bodies after the step `recipe` wants, whose state is there, can be solved from here on.
    bool meet(const SimulationRecipe& recipe, SimulationSource& source, const Submit& submit, QString* error);
    // A step had no room for all of its liquid, grains or volumes, as is known once the GPU is done (settle()):
    // prepare() simulates it again, with more.
    bool isShort(const SimulationState& state) const {
        return (!state.liquid.isEmpty() && state.liquid.report(finished_).lost > 0) ||
               (!state.grains.isEmpty() && state.grains.lost(finished_)) || std::any_of(state.volumes.begin(), state.volumes.end(), [this](const VolumeState& volume) { return volume.report(finished_).lost > 0; });
    }
    bool isShort(const SimulationRecipe& recipe);
    // The step prepare() gets to with no more than `most` to simulate.
    std::int32_t reach(const SimulationRecipe& recipe, SimulationSource& source, std::int32_t most);
    // A submission failed: forgets what is on the GPU and what never arrived. The states to start
    // again from stay, so little is simulated twice.
    void recover(std::uint64_t frame);
    // Forgets all.
    void clear(std::uint64_t frame);
    // The states to start again from, for the next device after a crash of the driver or for a
    // renderer that begins anew: they lie in RAM and on the drive.
    class Saved;
    std::shared_ptr<Saved> save();
    void adopt(std::shared_ptr<Saved> saved);
    // Every submission up to `finished` is done: what those wrote may move to the drive.
    void settle(std::uint64_t finished);
    // Those not used for a while go, more of them with little left on the GPU
    // (`available` bytes).
    void trim(std::uint64_t frame, std::uint64_t available);
    // Takes from the GPU all that this render has not asked for; the marks stay, to go on from
    // them. False: there was none.
    bool release(std::uint64_t frame);

    std::uint64_t steps() const noexcept { return steps_; } // simulated so far
    std::uint64_t loads() const noexcept { return loads_; } // baked frames brought up
    std::uint64_t bytes() const;      // on the GPU
    std::uint64_t savedBytes() const; // to start again from, in RAM and on the drive

private:
    static constexpr std::int32_t Interval = 12; // steps between two to start from
    // On the GPU while they take much of it, and in all of those no picture has asked for of late.
    static constexpr std::size_t KeptRuns = 4;
    // A picture can be several renders with simulations of their own, and those of the next one
    // go on from here: what was used within so many calls keeps its marks.
    static constexpr std::uint64_t Late = 32;
    static constexpr std::size_t KeptFrames = 3; // of bakes
    struct Mark { // a state outside of the GPU
        std::int32_t step = -1;
        bool passing = false; // where a run was when others needed the GPU; only the last one stays
        std::vector<ParticleSystem> systems;
        struct Volume {
            SimulationGrid grid;
            std::int32_t room = 0;
            bool flows = false;
            std::uint64_t file = 0; // VolumeState::file
        };
        std::vector<Volume> volumes;
        SimulationGrid liquid;
        std::int32_t liquidRoom = 0;
        SimulationGrid grains;
        std::int32_t grainRoom = 0;
        std::int32_t grainBodies = 0;
        DeformableModelHandle deformer;
        std::int32_t deformerBodies = 0;
        DeformerState::Rows deformerRows;
        std::uint64_t bytes = 0;
        // In chunks: a large state goes to the drive and comes back a few at a time, and
        // needs no RAM in one piece.
        struct Chunk {
            std::size_t bytes = 0;
            std::shared_ptr<FrameBufferBlock> filling; // until the GPU has written it
            TierBlock block;
        };
        std::vector<Chunk> chunks;
        std::uint64_t most = 0; // bytes a chunk was made for
        std::uint64_t frame = 0; // the GPU writes them in this one
    };
    struct Run {
        std::uint64_t key = 0;
        SimulationState now;
        std::vector<Mark> marks; // by step
        std::uint64_t used = 0;
        bool baked = false;
        float spare = 1.0F; // SimulationSolver::Grids
        std::int32_t coarser = 1;
        bool pushes = false; // bodies were solved with what this one did
    };
    const SimulationState* prepareOnce(const SimulationRecipe& recipe, SimulationSource& source, const PicturesOf& pictures, bool bakes, const Submit& submit,
                                       QString* error);
    const SimulationState* simulated(const SimulationRecipe& recipe, SimulationSource& source, const PicturesOf& pictures, const Submit& submit, QString* error);
    // A step of a state that is paged; a failure ends like one of `submit`.
    bool advancePaged(const SimulationRecipe& recipe, SimulationSource& source, const PicturesOf& pictures, const Submit& submit, SimulationState* state, QString* error);
    // The bodies of the next step are known, or what flows round those of this one is
    // measured. False with an empty error: it does not go on from here.
    bool meet(Run& run, const SimulationRecipe& recipe, BodyExchange& exchange, const Submit& submit, QString* error);
    // `model`: of its deformables, null: it has none.
    bool upload(const SimulationSolver::Recording& to, const SimulationFrame& frame, const DeformableModelHandle& model, SimulationState* out, QString* error);
    Run* find(std::uint64_t key);
    void drop(Run& run, std::uint64_t frame);
    void leave(Run& run, std::uint64_t frame); // the GPU, but for the marks
    bool save(const SimulationSolver::Recording& to, const SimulationState& state, Mark* out);
    // The state of the last mark up to `step` into run.now; false with an empty error: there is none.
    bool restore(const SimulationSolver::Recording& to, Run& run, std::int32_t step, QString* error);
    void thin(Run& run);
    void keep(std::shared_ptr<const FrameBufferBlock> data, std::uint64_t frame);
    void keep(Mark& mark); // what the GPU still writes of it

    SceneGpu& gpu_;
    SimulationSolver& solver_;
    BodyProbe probe_;
    const std::uint64_t chunk_;
    std::list<Run> runs_; // addresses stay
    std::uint64_t call_ = 0;
    std::uint64_t crowded_ = 0; // the last call when one that is still needed had to leave the GPU
    std::uint64_t frame_ = 0; // last one recorded
    std::uint64_t finished_ = 0;
    std::uint64_t steps_ = 0;
    std::uint64_t loads_ = 0;
    std::shared_ptr<MemoryTierManager> memory_; // with the first mark
    std::shared_ptr<VulkanHostFramePool> pool_;
    std::vector<std::pair<std::uint64_t, std::shared_ptr<const FrameBufferBlock>>> kept_; // the GPU uses them until then
};

class SimulationStates::Saved final {
    friend class SimulationStates;
    std::list<Run> runs;
    std::shared_ptr<VulkanHostFramePool> pool;
};

// A state into host memory: record() in one submission, read() once it is done. Paged
// particles stay where they are: the frame is right until the next step.
class SimulationReader final {
public:
    explicit SimulationReader(SceneGpu& gpu) : gpu_(gpu) {}
    ~SimulationReader() { gpu_.destroy(host_); }
    bool record(const SimulationSolver::Recording& to, const SimulationState& state, QString* error);
    void read(SimulationFrame* out) const;

private:
    struct Volume {
        SimulationGrid grid;
        bool flows = false;
        VkDeviceSize list = 0; // where they lie
        VkDeviceSize scalars = 0;
        VkDeviceSize velocity = 0;
    };
    void readLiquid(LiquidFrame* out) const;
    void readVolume(const Volume& volume, VolumeFrame* out) const;

    SceneGpu& gpu_;
    GpuBuffer host_;
    std::int32_t step_ = 0;
    std::vector<ParticleSystem> systems_;
    std::vector<VkDeviceSize> chunks_; // where each lies
    VkDeviceSize liquid_ = 0;          // and the liquid behind them
    VkDeviceSize deformer_ = 0;        // and what bends
    std::size_t deformerFloats_ = 0;
    std::vector<Volume> volumes_;
    SimulationGrid liquidGrid_;
    std::int32_t liquidRoom_ = 0;
    std::shared_ptr<const ParticlePages> pages_;
};
