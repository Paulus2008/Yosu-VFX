#pragma once

#include "GrainState.h"

#include "backend/RenderCore/Compute/ComputePrograms.h"
#include "backend/Simulation/SimulationStep.h"

#include <cstdint>
#include <vector>

// Sand and snow as compute passes (Shaders/grains.comp): the material point method in
// small parts of a step, as many as the stiffness of the material takes. Rigid bodies are in
// the way of the grains, and what they feel is added up (BodyProbe reads it). Only records.
class GranularSolver final {
public:
    // The system of particles that shows the grains, in the buffer of all.
    struct Seen {
        VkBuffer words = VK_NULL_HANDLE;
        std::uint32_t base = 0;
        std::int32_t capacity = 0;
    };
    struct Moment { // `part` of the `parts` of a frame
        std::int32_t step = 0;
        double seconds = 0.0; // when the frame begins
        double frameSeconds = 0.0;
        int part = 0;
        int parts = 1;
    };

    explicit GranularSolver(SceneGpu& gpu);
    ~GranularSolver(); // the device is idle

    bool allocate(const SimulationGrid& grid, std::int32_t room, std::int32_t bodies, GrainState* out, QString* error);
    // What is there from the start, into a new state.
    bool fill(const ComputeRecording& to, const SimulationStep& step, const std::vector<ComputeBinding>& tables, const Seen& seen, GrainState* state, QString* error);
    // ParticleSolver moves `seen` on by the rest of the way: to where the grains are then.
    bool advance(const ComputeRecording& to, const SimulationStep& step, const std::vector<ComputeBinding>& tables, const Moment& now, const Seen& seen, GrainState* state,
                 QString* error);
    void report(const ComputeRecording& to, std::int32_t step, GrainState* state);
    void retire(GrainState& state, std::uint64_t frame);
    void dropScratch(std::uint64_t frame);

    // Parts a frame is solved in, and how much softer than asked for the material is so
    // that these are enough.
    struct Pace {
        int parts = 1;
        float softer = 1.0F;
    };
    static Pace paceOf(const SimulationStep& step, double frameSeconds);

private:
    enum Program : std::size_t { Arguments, Mark, List, Solid, Clear, Mask, Emit, Scatter, Grid, Gather, Settle, Publish, Programs };
    struct Push;
    class Recorder;
    bool prepare(const ComputeRecording& to, const SimulationStep& step, const std::vector<ComputeBinding>& tables, const Seen& seen, GrainState* state, VkDescriptorSet* set,
                 QString* error);
    Push pushOf(const SimulationStep& step, const Seen& seen, const GrainState& state, double frameSeconds) const;
    // Memory for the blocks the grains get to in the parts to come.
    void spread(Recorder& run, const Push& base);
    void pour(Recorder& run, const SimulationStep& step, const Push& base, int seed, bool once);

    SceneGpu& gpu_;
    ComputePrograms programs_;
    struct Scratch {
        GpuBuffer blocks;
        GpuBuffer nodes;
        GpuBuffer solid;
        std::int32_t places = 0;
        std::uint64_t frame = 0;
    } scratch_;
};
