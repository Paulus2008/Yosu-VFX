#pragma once

#include "SimulationSolver.h"

#include "backend/Simulation/Rigid/RigidFlow.h"

#include <vector>

// Measures on the GPU what the volumes, the liquid, the grains and what bends of a state
// do to rigid bodies (Shaders/body_probe.comp): record() in a submission, read() once that is done.
class BodyProbe final {
public:
    explicit BodyProbe(SceneGpu& gpu);
    ~BodyProbe(); // the device is idle
    BodyProbe(const BodyProbe&) = delete;
    BodyProbe& operator=(const BodyProbe&) = delete;

    // `moment` says how strongly each pushes. What it recorded before was read, or is no
    // longer wanted.
    bool record(const ComputeRecording& to, const SimulationState& state, const SimulationMoment& moment, const RigidFrame& bodies, QString* error);
    std::vector<RigidFlow> read() const; // by body

private:
    struct Push;
    SceneGpu& gpu_;
    ComputePrograms programs_;
    VkSampler smooth_ = VK_NULL_HANDLE;
    GpuBuffer bodies_; // mapped, both
    GpuBuffer flows_;
    std::size_t count_ = 0;
};
