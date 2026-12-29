#pragma once

#include "VolumeBricks.h"

#include "backend/RenderCore/Simulation/SimulationTables.h"

#include <array>
#include <cstdint>
#include <list>
#include <vector>

// The steps of smoke and fire (Shaders/volume.comp), of a finer volume that follows a
// coarse one (volume_detail.comp), and how light gets through. Only records.
class VolumeSolver final {
public:
    struct Time {
        std::int32_t step = 0;
        double seconds = 0.0; // where the frame begins
        double frame = 0.0;   // how long it is
    };

    explicit VolumeSolver(SceneGpu& gpu);
    ~VolumeSolver(); // the device is idle

    bool initialize(QString* error);
    VolumeBricks& bricks() noexcept { return bricks_; }

    // An empty state for volume `index` of a first step; `state.grid` and `spare` are set.
    bool begin(const ComputeRecording& to, const SimulationStep& first, std::size_t index, VolumeState* state, QString* error);
    // One frame of volume `index`. `all`: by SimulationStep::volumes; those before it are done.
    bool advance(const ComputeRecording& to, const SimulationStep& step, std::size_t index, const std::vector<ComputeBinding>& tables, const Time& time,
                 std::vector<VolumeState>* all, QString* error);

    static constexpr int LightsASlab = 4;
    // A light: the way to it (w 0) or its place (w 1), in cells of the grid.
    using Light = std::array<float, 4>;
    // How much of each light reaches a place, into `out` over the box round all bricks:
    // slabs along z of `slices` each, four lights a slab, a channel each. `stride`: cells.
    bool light(const ComputeRecording& to, const VolumeState& state, float absorption, const std::vector<Light>& lights, const GpuImage& out, int slices, float stride,
               QString* error);

    // Images only the steps need, unused since `frame`.
    void dropScratch(std::uint64_t frame);

private:
    enum Program : std::size_t { Carry, Correct, Feed, Curl, Force, Diverge, Press, Project, Lit, Want, Drift, Sharpen, Mean, Match };
    enum Layout : std::size_t { Solving, Detailing };
    struct Push;
    struct DetailPush;
    static std::vector<ComputePrograms::Layout> layouts();
    struct Scratch { // atlases of the same room as those of a state, with which they change places
        std::int32_t room = 0;
        GpuImage spare; // changes places with the field a pass makes anew
        GpuImage guess;
        GpuImage divergence;
        std::uint64_t frame = 0; // last used
    };
    Scratch* scratchOf(const ComputeRecording& to, std::int32_t room, bool flows, QString* error);
    struct Fields {
        VkImageView velocity, scalars, guess, out, pressure, divergence;
    };
    bool run(const ComputeRecording& to, Program program, const Push& push, const std::vector<ComputeBinding>& tables, const VolumeState& state, const Fields& fields,
             const std::array<std::uint32_t, 3>& groups, QString* error); // groups 0: a workgroup a brick
    bool solve(const ComputeRecording& to, const SimulationStep& step, std::size_t index, const std::vector<ComputeBinding>& tables, const Time& time, VolumeState* state, QString* error);
    bool refine(const ComputeRecording& to, const SimulationStep& step, std::size_t index, const Time& time, const VolumeState& coarse, VolumeState* state, QString* error);

    SceneGpu& gpu_;
    SimulationTables tables_; // of the lights
    VolumeBricks bricks_;
    ComputePrograms programs_;
    VkSampler smooth_ = VK_NULL_HANDLE;
    std::list<Scratch> scratch_;
};
