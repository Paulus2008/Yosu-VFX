#pragma once

#include "backend/RenderCore/Particles/ParticleSplats.h"
#include "backend/RenderCore/Volumes/VolumeState.h"
#include "backend/Scene3D/Render/SceneFrameData.h"
#include "backend/Simulation/SimulationParameters.h"

#include <array>
#include <cstdint>
#include <memory>
#include <vector>

// What a scene shows of its simulations at one step, copied on the GPU for whoever looks at
// it for longer than the simulation stands still: the path tracer
// (VulkanSceneRenderer::matter()). Nothing in it changes any more; it may outlive the
// simulation, and goes with its last reader.
struct SimulationMatter {
    struct Volume {
        std::size_t simulation = 0; // of SceneFrameData::simulations
        SimulationGrid grid;
        GpuImage table; // VolumeState; GENERAL
        GpuImage scalars;
        GpuImage velocityTable; // null: nobody asks how it moves
        GpuImage velocity;
        GpuBuffer box; // VolumeBricks::Head::low and high
        std::array<float, VolumeLook::Count> look{};
    };
    struct Crowd {
        static constexpr std::uint32_t ParticleBytes = 48;
        static constexpr std::uint32_t BoxBytes = 24;
        std::size_t simulation = 0;
        GpuBuffer particles; // Shaders/PathTracing/crowds.glsl
        GpuBuffer boxes;     // round each, of the simulation; one of no numbers: nobody is there
        std::uint32_t count = 0;
        bool glows = false; // some of them may
    };
    std::vector<Volume> volumes;
    std::vector<Crowd> crowds;

    void destroy(SceneGpu& gpu);
    void retire(SceneGpu& gpu, std::uint64_t frame);
};

// Makes them. Only records.
class SimulationMatters final {
public:
    explicit SimulationMatters(SceneGpu& gpu);
    ~SimulationMatters();
    SimulationMatters(const SimulationMatters&) = delete;
    SimulationMatters& operator=(const SimulationMatters&) = delete;

    // `moves`: with its velocity, for motion blur.
    bool volume(const ComputeRecording& to, const VolumeState& state, const VolumeState& flow, bool moves, SimulationMatter::Volume* out, QString* error);
    // How many splats there are: known once the GPU is done with the recording (counted()).
    bool count(const ComputeRecording& to, const ParticleSplats::List& list, QString* error);
    std::uint32_t counted() const;
    // `count` splats of one simulation, all there are; `earliest`, `latest`: seconds since the step, while the
    // shutter is open; `wider`: by how much its world stretches it unevenly.
    bool crowd(const ComputeRecording& to, const ParticleSplats::Scene& scene, const ParticleSplats::List& list, std::uint32_t count, float earliest, float latest, float wider,
               SimulationMatter::Crowd* out, QString* error);

private:
    SceneGpu& gpu_;
    ComputePrograms programs_;
    GpuBuffer counted_; // mapped: spheres, discs
};
