#pragma once

#include "DeformerState.h"

#include "backend/RenderCore/Compute/ComputePrograms.h"
#include "backend/RenderCore/Volumes/VolumeState.h"
#include "backend/Simulation/SimulationStep.h"

#include <cstdint>
#include <list>
#include <vector>

// Cloth, ropes and soft bodies as compute passes (Shaders/deform.comp), extended position
// based dynamics. Rigid bodies are in their way, and what those feel is added up (BodyProbe
// reads it); volumes blow at them. Only records.
class DeformerSolver final {
public:
    struct Moment {
        double seconds = 0.0; // when the frame begins
        double frameSeconds = 0.0;
    };

    explicit DeformerSolver(SceneGpu& gpu);
    ~DeformerSolver(); // the device is idle
    DeformerSolver(const DeformerSolver&) = delete;
    DeformerSolver& operator=(const DeformerSolver&) = delete;

    bool allocate(DeformableModelHandle model, std::int32_t bodies, DeformerState* out, QString* error);
    // `floats` of the model's size into a new state, as they are at the start or in a bake;
    // `bodies`: the rigid ones then, whose way goes on from there.
    bool load(const ComputeRecording& to, const std::vector<float>& floats, const std::vector<BodyRecord>& bodies, double frameSeconds, DeformerState* state, QString* error);
    bool advance(const ComputeRecording& to, const SimulationStep& step, const std::vector<ComputeBinding>& tables, const std::vector<VolumeState>& volumes, const Moment& now,
                 DeformerState* state, QString* error);
    void retire(DeformerState& state, std::uint64_t frame);
    void dropScratch(std::uint64_t frame);

private:
    enum Program : std::size_t { Load, Predict, Stretch, Bend, Chain, Rod, Turn, Solid, Tether, Cells, Press, Contact, Finish, Settle, Meet, Air, Programs };
    struct Push;
    struct Rows { // of a model
        std::uint64_t key = 0;
        std::uint64_t frame = 0;
        GpuBuffer all; // one after the other
        VkDeviceSize at[4] = {}; // points, constraints, faces, rods
        VkDeviceSize sizes[4] = {};
    };
    const Rows* rowsOf(const ComputeRecording& to, const DeformableModel& model, QString* error);
    // The rows of `pushes` in the order the bodies have now: what breaks moves all behind it.
    bool follow(const ComputeRecording& to, const std::vector<BodyRecord>& bodies, DeformerState* state, QString* error);
    bool blow(const ComputeRecording& to, const SimulationStep& step, const std::vector<VolumeState>& volumes, const DeformerState& state, QString* error);

    SceneGpu& gpu_;
    ComputePrograms programs_;
    VkSampler smooth_ = VK_NULL_HANDLE;
    std::list<Rows> rows_; // last used in front
    struct Scratch {
        GpuBuffer points;
        GpuBuffer cells;
        std::uint64_t frame = 0;
    } scratch_;
};
