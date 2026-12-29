#pragma once

#include "SimulationTables.h"

#include "backend/RenderCore/Deformable/DeformerSolver.h"
#include "backend/RenderCore/Granular/GranularSolver.h"
#include "backend/RenderCore/Liquid/LiquidSolver.h"
#include "backend/RenderCore/Liquid/Whitewater.h"
#include "backend/RenderCore/Particles/ParticlePager.h"
#include "backend/RenderCore/Volumes/VolumeSolver.h"

#include <cstdint>
#include <memory>
#include <utility>
#include <vector>

// Everything a simulation is at a step: what the next step and the picture need.
struct SimulationState {
    std::int32_t step = 0;
    std::uint64_t content = 0; // what it holds, for those who keep something made of it
    float particleShare = 1.0F; // each stands for so many: a draft
    std::int32_t coarser = 1;   // than wanted: the GPU has no more room
    std::vector<ParticleSystem> systems;
    GpuBuffer particles; // the systems one after another (ParticleChunk)
    // Too many for the GPU: they are here instead, and `store` is what steps change.
    std::shared_ptr<const ParticlePages> pages;
    std::shared_ptr<ParticleStore> store;
    GpuBuffer counts;     // children born so far, by system
    std::vector<VolumeState> volumes; // by SimulationStep::volumes; one without a grid has no file
    LiquidState liquid;
    GrainState grains;
    DeformerState deformer;

    std::uint64_t bytes() const noexcept {
        std::uint64_t sum = particles.size + counts.size + liquid.bytes() + grains.bytes() + deformer.bytes();
        for (const VolumeState& volume : volumes) {
            sum += volume.bytes();
        }
        return sum;
    }
};

// The steps of a simulation as compute passes: particles (ParticleSolver), volumes
// (VolumeSolver), a liquid (LiquidSolver), grains (GranularSolver) and what bends
// (DeformerSolver), in the order in which they need each other.
// It only records: the renderer that owns it brings command buffer, descriptors and
// lock, and nothing here waits for the GPU or reads from it. Only particles that do not fit
// on the GPU (ParticlePager) are submitted by themselves and waited for.
class SimulationSolver final {
public:
    using Recording = ComputeRecording;
    using Pictures = ParticleSolver::Pictures;

    SimulationSolver(SceneGpu& gpu, VulkanContext::Queue queue);
    ~SimulationSolver(); // the device is idle

    // Made with the first simulation.
    bool initialize(QString* error);

    // What a state is solved on; empty: without it.
    struct Grids {
        std::vector<SimulationGrid> volumes;
        SimulationGrid liquid;
        float spare = 1.0F; // LiquidState, VolumeState
    };
    // The state before the first step: empty, but for the liquid that is there from the start.
    bool begin(const Recording& to, const SimulationRecipe& recipe, const SimulationStep& first, const Grids& grids, SimulationState* out, QString* error);
    // One frame further. `state` may have been made in the same recording.
    bool advance(const Recording& to, const SimulationRecipe& recipe, const SimulationStep& step, const Pictures& pictures,
                 SimulationState* state, QString* error);
    // The same for a state with a store, in three: beginPaged() records, then
    // advancePaged() between submissions, and endPaged() records again.
    struct PagedStep {
        std::vector<ComputeBinding> tables;
        Pictures pictures;
        VkImageView blank = VK_NULL_HANDLE;
        std::uint64_t frame = 0;
    };
    bool beginPaged(const Recording& to, const SimulationStep& step, Pictures pictures, PagedStep* out, QString* error);
    bool advancePaged(const PagedStep& paged, const SimulationRecipe& recipe, const SimulationStep& step, SimulationState* state, QString* error);
    bool endPaged(const Recording& to, const SimulationRecipe& recipe, const SimulationStep& step, SimulationState* state, QString* error);
    LiquidSolver& liquid() noexcept { return liquid_; }
    GranularSolver& grains() noexcept { return grains_; }
    DeformerSolver& deformer() noexcept { return deformer_; }
    VolumeSolver& volumes() noexcept { return volumes_; }
    ParticlePager& pager() noexcept { return pager_; }
    const ParticlePager& pager() const noexcept { return pager_; }
    void retire(SimulationState& state, std::uint64_t frame);
    // Images and buffers only the steps need, unused since `frame`.
    void dropScratch(std::uint64_t frame);

    // Room for the particles, the liquid and the grains of a state of this shape; undefined contents.
    bool allocate(const Recording& to, SimulationState* state, QString* error);

    static void barrier(VkCommandBuffer command) { ComputePrograms::barrier(command); }

private:
    bool particles(const Recording& to, const SimulationStep& step, const std::vector<ComputeBinding>& tables, const Pictures& pictures,
                   double seconds, int substeps, double frameSeconds, SimulationState* state, QString* error);
    // What follows the particles in a step.
    bool finishStep(const Recording& to, const SimulationRecipe& recipe, const SimulationStep& step, const std::vector<ComputeBinding>& tables, SimulationState* state,
                    QString* error);
    static bool hold(const SimulationState& state, QString* error);
    static GranularSolver::Seen seenAs(const SimulationStep& step, const SimulationState& state);
    bool ensureTraces(const Recording& to, const SimulationStep& step, QString* error);
    // What `systems` give off, into the volumes.
    bool inject(const Recording& to, const SimulationStep& step, float dt, const std::vector<ParticleSolver::Window>& windows, SimulationState* state, QString* error);

    SceneGpu& gpu_;
    SimulationTables tables_;
    ParticleSolver particles_;
    ParticlePager pager_;
    LiquidSolver liquid_;
    Whitewater whitewater_;
    GranularSolver grains_;
    DeformerSolver deformer_;
    VolumeSolver volumes_;
    struct Traces {
        struct OfSystem {
            std::uint32_t ways = 0; // its first
            VkDeviceSize offsets = 0;
        };
        GpuBuffer ways;     // of the last step (particles.comp)
        GpuBuffer offsets;  // of the children, by spawned system
        std::vector<OfSystem> ofSystem;
        std::uint64_t frame = 0;
    } traces_;
};
