#pragma once

#include "LiquidState.h"
#include "OceanWaves.h"

#include "backend/RenderCore/Compute/ComputePrograms.h"
#include "backend/Simulation/SimulationStep.h"

#include <cstdint>
#include <vector>

// A liquid with a free surface as compute passes: FLIP with affine particles (APIC) on a
// staggered grid, in a band below the surface if wanted. The pressure is solved by
// conjugate gradients with a multigrid V-cycle, on the GPU to the end: the passes that
// are not needed any more run with no workgroups. Only records, never waits.
class LiquidSolver final {
public:
    struct Moment {
        std::int32_t step = 0;    // the one this begins from
        double seconds = 0.0;     // there
        double frameSeconds = 0.0;
    };

    explicit LiquidSolver(SceneGpu& gpu);
    ~LiquidSolver(); // the device is idle

    // Room for a liquid with this grid and this many particles; undefined contents.
    bool allocate(const SimulationGrid& grid, std::int32_t room, LiquidState* out, QString* error);
    // Without a drop.
    void clear(const ComputeRecording& to, LiquidState* state);
    // With what the sources of the first step fill once.
    bool fill(const ComputeRecording& to, const SimulationStep& step, const std::vector<ComputeBinding>& tables, double frameSeconds, LiquidState* state, QString* error);
    // What `frame` holds, into a state of its grid with room for its particles.
    bool load(const ComputeRecording& to, const LiquidFrame& frame, LiquidState* state, QString* error);
    // The state is that of `step`: has the GPU say how much there is.
    void report(const ComputeRecording& to, std::int32_t step, LiquidState* state);
    // One frame further. `tables`: SimulationTables of `step`.
    bool advance(const ComputeRecording& to, const SimulationStep& step, const std::vector<ComputeBinding>& tables, const Moment& now, LiquidState* state, QString* error);
    // More room if the sources of `step` could need it: what the GPU last said there is,
    // and what they may have brought since. The particles stay.
    bool grow(const ComputeRecording& to, const SimulationStep& step, double frameSeconds, LiquidState* state, QString* error);
    void retire(LiquidState& state, std::uint64_t frame);
    // Buffers only the steps need, unused since `frame`.
    void dropScratch(std::uint64_t frame);

    // Particles the sources of this step may bring at most.
    static std::int64_t particlesOf(const SimulationStep::Liquid& liquid, const SimulationGrid& grid, double cubicMetres);
    // Parts a frame is cut into: as many as wanted, more if what falls through the whole
    // height would cross too many cells in one, or ripples of the surface tension would.
    static int partsOf(const SimulationStep& step, const SimulationGrid& grid, double frameSeconds);
    // Room to begin with.
    static std::int32_t roomOf(const SimulationStep::Liquid& liquid, const SimulationGrid& grid, float spare);
    static float bandOf(const std::vector<float>& solver); // cells; 0: particles everywhere
    static int wallsOf(float walls, bool sea = false); // closed sides, a bit each; 64: open to the sea
    static float shareOf(const std::vector<float>& solver); // of a cell a particle fills
    static constexpr int ParticleArguments = 24;            // word of the head: workgroups for all particles
    static std::uint64_t bytesOf(const SimulationGrid& grid, std::int32_t room); // with what the steps need

    // Bytes the steps share.
    struct Scratch {
        SimulationGrid grid;
        GpuBuffer before, work, solid, coefficients, vectors, blocks;
        std::uint64_t frame = 0; // last used
    };
    OceanWaves& sea() noexcept { return sea_; } // for who makes its surface
    // For who makes the surface: nothing in it outlives a step.
    const Scratch* scratch(std::uint64_t frame, const SimulationGrid& grid, QString* error);

private:
    struct Push;
    class Recorder;
    enum Program : std::size_t {
        Arguments, Mask, Drive, Scatter, Spread, Gather, Holes, Move,
        Emit, Weigh, Seed, Mark, Active, List, Clear, Solid, Carry, Combine, Deepen, Curl, Force, Viscous, Extend, Sea, Wall, Back,
        Curve, Build, Coarsen, Start, Relax, Solve, Restrict, Apply, Sum, Scalar, Advance, Turn, Project,
        Programs
    };
    bool ensureScratch(const SimulationGrid& grid, std::uint64_t frame, QString* error);
    bool prepare(const ComputeRecording& to, const std::vector<ComputeBinding>& tables, const LiquidState& state, VkDescriptorSet* set, QString* error);
    bool seaAt(const ComputeRecording& to, const SimulationStep::Liquid& liquid, const LiquidState& state, double seconds, QString* error);
    static Push pushOf(const SimulationStep& step, const LiquidState& state, double frameSeconds, int parts);
    void mask(Recorder& run, const Push& base, int edge);
    void pour(Recorder& run, const SimulationStep& step, const Push& base, int seed, bool once);
    void gather(Recorder& run, const SimulationStep& step, const Push& base);
    void solvePressure(Recorder& run, const Push& base, int rounds, float rest);

    SceneGpu& gpu_;
    ComputePrograms programs_;
    OceanWaves sea_;
    Scratch scratch_;
    bool fresh_ = true; // nothing has been written into scratch_
};
