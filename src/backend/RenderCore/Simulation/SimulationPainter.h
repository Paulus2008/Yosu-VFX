#pragma once

#include "SimulationSolver.h"

#include "backend/RenderCore/Particles/ParticleSplats.h"
#include "backend/RenderCore/Scene3D/ScenePipelines.h"
#include "backend/Scene3D/Render/SceneFrameData.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <optional>
#include <vector>

// Draws the states of simulations in the passes of the 3D renderer
// (Shaders/scene3d_particle, scene3d_volume; ParticleSplats). Solid particles are
// surfaces like any other. The soft and glowing ones of all simulations are discs in one
// order from front to back, and every disc lies among surfaces and volumes at its own
// distance. All volumes of a scene are gone through together. Only records, like
// everything here.
class SimulationPainter final {
public:
    // The particles of a render: resolved once, used by every pass.
    struct Drawn {
        ParticleSplats::Scene scene;
        ParticleSplats::List list;
        VkDescriptorSet set = VK_NULL_HANDLE;
        bool solid = false;        // some of them are spheres
        bool soft = false;         // and some discs
        std::uint64_t content = 0; // of what the spheres show, 0 = there are none

        bool hasDiscs() const noexcept { return soft; }
    };
    // The volumes of a render: bindings 8 to 10 of the frame (Scene3D/volumes.glsl, lists.glsl).
    struct Volumes {
        std::vector<unsigned char> table;
        std::vector<std::uint32_t> lists; // of the frame, then what the volumes add
        std::vector<VkDescriptorImageInfo> lights; // two for each: of the lights, of the sky
        struct Box { // where the GPU knows best: into the table
            VkBuffer from = VK_NULL_HANDLE;
            VkBufferCopy copy{};
        };
        std::vector<Box> boxes;
        VkDescriptorSet set = VK_NULL_HANDLE;
        std::int32_t count = 0;
        bool sight = false; // discs see through them
    };

    SimulationPainter(SceneGpu& gpu, ScenePipelines& pipelines, SimulationSolver& solver, DeepBufferPool& pool)
        : gpu_(gpu), pipelines_(pipelines), solver_(solver), splats_(gpu, pool) {}
    ~SimulationPainter(); // the device is idle

    // Outside of a render pass, before the blocks of the frame are written: they name
    // volumes(). `states`: by SceneFrameData::simulations, null = nothing to see.
    // `opaqueDistance`: of a deep picture, else null. `sorted`: the discs will be drawn
    // between layers, once order() was called.
    bool prepare(const SimulationSolver::Recording& to, const SceneFrameData& frame, const std::vector<const SimulationState*>& states,
                 VkImageView opaqueDistance, bool sorted, Drawn* drawn, QString* error);
    // Before a render whose particles do not all lie on the GPU: takes those that can be
    // seen at any of `moments` out of all of them, chunk by chunk. gather() records, then
    // gatherPages() between submissions; every prepare() until release() draws these.
    static bool isPaged(const std::vector<const SimulationState*>& states);
    // More particles than a list can take: many are dead or out of sight, so those that
    // are drawn have to be counted first. Else a share stands for all.
    bool isCrowded(const SceneFrameData& frame, const std::vector<const SimulationState*>& states) const;
    // `everywhere`: also those no camera sees. `counting`: only how many (Drawn::list.counters);
    // what the CPU has read of that goes to expect(), for the next gather().
    bool gather(const SimulationSolver::Recording& to, const std::vector<const SceneFrameData*>& moments, const std::vector<const SimulationState*>& states, bool everywhere,
                bool counting, QString* error);
    void expect(std::int64_t particles) { expected_ = particles; }
    bool gatherPages(const std::vector<const SimulationState*>& states, VkImageView blank, std::uint64_t frame, QString* error);
    // What was gathered, in this recording; without a list: nothing.
    bool gathered(const SimulationSolver::Recording& to, const std::vector<const SceneFrameData*>& moments, const std::vector<const SimulationState*>& states, Drawn* out,
                  QString* error);
    void release() {
        gathered_ = {};
        expected_.reset();
    }
    const Volumes& volumes() const noexcept { return volumes_; }
    // The discs front to back, those hidden by what the picture shows so far left out.
    // `depth`: of that, with `samples` a pixel. Outside of a pass.
    bool order(const SimulationSolver::Recording& to, const SceneFrameData& frame, VkImageView depth, int samples, Drawn* drawn, QString* error);
    // What the discs see of the volumes, once the shadow maps are there.
    bool look(const SimulationSolver::Recording& to, VkDescriptorSet blocks, QString* error);

    // Within a pass, with the blocks of the frame bound as set 0: spheres (Sphere,
    // SphereShadow, SphereDeep, SphereData), volumes into layers (VolumeData), discs over
    // each other (DiscMedia), or discs and volumes as deep samples (DiscCount,
    // VolumeCount ...; both with `set2`).
    bool draw(VkCommandBuffer command, const Drawn& drawn, SceneProgram program, const ScenePassKey& pass, const ScenePush& push,
              VkDescriptorSet blocks, VkDescriptorSet set2, QString* error);
    // What no frame since `frame` needed.
    void trim(std::uint64_t frame);

private:
    struct Light { // of a volume, kept while neither changes
        std::uint64_t key = 0;
        GpuImage image;
        std::uint64_t frame = 0;
    };
    struct LightGrid {
        const GpuImage* image = nullptr;
        std::vector<std::int32_t> places; // of each light of the frame; -1: it has none
        std::int32_t slices = 1;
        std::int32_t slabs = 1;
    };
    // The particles of a frame, by simulation.
    struct Shown {
        struct Part {
            const SimulationState* state;
            std::vector<ParticleSplats::Stretch> stretches; // by system; of none if it is not drawn
        };
        std::vector<Part> parts;
        std::int64_t particles = 0;
    };
    // Tables and what is drawn; `moments`: seen from the cameras of all of them.
    bool describe(const SimulationSolver::Recording& to, const std::vector<const SceneFrameData*>& moments, const std::vector<const SimulationState*>& states, Shown* shown,
                  Drawn* out, QString* error);
    struct Gathered {
        Shown shown;
        ParticleSplats::Scene scene;
        ParticleSplats::List list;
    };
    bool initialize(const SimulationSolver::Recording& to, QString* error);
    struct Medium { // a volume and how it is seen
        const SceneSimulationDraw& simulation;
        const VolumeState& state;
        std::uint64_t content;
        float absorption;
    };
    bool lightOf(const SimulationSolver::Recording& to, const SceneFrameData& frame, const Medium& medium, LightGrid* out, QString* error);
    bool skyOf(const SimulationSolver::Recording& to, const Medium& medium, LightGrid* out, QString* error);
    // `lights` through it into a picture of `size`; `stride`: cells.
    bool shine(const SimulationSolver::Recording& to, const Medium& medium, const std::vector<VolumeSolver::Light>& lights, const std::array<int, 3>& size, float stride,
               LightGrid* out, QString* error);
    bool prepareVolumes(const SimulationSolver::Recording& to, const SceneFrameData& frame, const std::vector<const SimulationState*>& states,
                        VkImageView opaqueDistance, QString* error);
    bool prepareParticles(const SimulationSolver::Recording& to, const SceneFrameData& frame, const std::vector<const SimulationState*>& states,
                          bool sorted, Drawn* out, QString* error);
    bool bindParticles(const SimulationSolver::Recording& to, Drawn* drawn, QString* error);
    bool ensureSight(const SimulationSolver::Recording& to, int width, int height, QString* error);

    SceneGpu& gpu_;
    ScenePipelines& pipelines_;
    SimulationSolver& solver_;
    ParticleSplats splats_;
    Gathered gathered_;
    std::optional<std::int64_t> expected_; // to be drawn
    GpuImage blankField_; // for simulations without a volume
    VkSampler smooth_ = VK_NULL_HANDLE;
    std::vector<Light> lights_;
    Volumes volumes_;
    GpuImage sight_; // scene3d_volume.comp
    std::uint64_t sightFrame_ = 0;
};
