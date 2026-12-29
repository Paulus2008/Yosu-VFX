#pragma once

#include "SimulationParameters.h"

#include "backend/Scene3D/Model/Scene3D.h"
#include "backend/Scene3D/Graph/SceneRecipe.h"
#include "backend/Scene3D/Math/Matrix4.h"

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

// One node of a simulation at a frame, keyframes and links applied.
struct SimulationRow {
    SimulationOp op = SimulationOp::Emitter;
    std::vector<float> values;
    // Emitters, spawns and sources: what a 3D track does to them.
    Mat4 placement;
    std::shared_ptr<const SceneRecipe> geometry; // on its Geometry port
    std::shared_ptr<const SceneRecipe> camera;   // Collision with a depth picture
    std::int32_t picture = -1;                   // row of SimulationMoment::pictures
    std::int32_t field = -1;                     // row of what is wired to its Field port
    std::string text;                            // Age: LifeCurves; VolumeFile: its path; fields: SimulationField
};

// The graph of a simulation at a frame: rows, and who acts on whom.
struct SimulationMoment {
    // The particles of one emitter, or the children a spawn makes of a system before.
    struct System {
        std::int32_t emitter = -1; // or spawn
        std::vector<std::int32_t> forces; // from the emitter on; advections too
        std::vector<std::int32_t> colliders;
        std::int32_t parent = -1; // a system before this one
        std::int32_t age = -1;
        std::vector<std::int32_t> flows; // by `forces`: the volume that moves them or that its field reads, or -1
        bool shown = true;        // else only others need it
        bool sameAs(const System& o) const {
            return emitter == o.emitter && parent == o.parent && age == o.age && forces == o.forces && flows == o.flows && colliders == o.colliders;
        }
    };
    struct Injection { // particles that feed a volume
        std::int32_t row = -1;
        std::vector<std::int32_t> systems;
    };
    struct Volume {
        std::int32_t solver = -1; // or the file of it
        std::vector<std::int32_t> sources;
        std::vector<Injection> injections;
        std::vector<std::int32_t> forces;
        std::vector<std::int32_t> obstacles;
        std::int32_t guide = -1; // a volume before this one, finer than which it is (VolumeUpres)
        bool bodies = false;     // the rigid ones are in its way, and it moves them
        bool shown = false;      // else only others need it
    };
    std::vector<SimulationRow> rows;
    struct Rigid { // bodies that fall
        struct Object {
            std::int32_t row = -1;
            std::vector<std::int32_t> steps; // fractures, constraints and forces that act on it, from it on
            std::int32_t node = 0;           // of the graph: its materials
        };
        std::int32_t solver = -1; // -1: there are none
        std::vector<Object> objects;
    };
    struct Matter { // that flows: a solver with what lies above it
        std::int32_t solver = -1; // -1: there is none
        std::vector<std::int32_t> sources;
        std::vector<std::int32_t> forces;
        std::vector<std::int32_t> colliders;
        bool bodies = false; // the rigid ones are in its way
    };
    struct Liquid : Matter {
        std::int32_t surface = -1; // -1: only its particles are seen
        std::int32_t ocean = -1;   // the sea round it, or that alone
        bool isSeen() const noexcept { return surface >= 0 && (solver >= 0 || ocean >= 0); }
    };
    std::vector<System> systems;
    Rigid rigid;
    Liquid liquid;
    Matter grains; // one of the systems shows them
    struct Deformer { // cloth, ropes and soft bodies
        struct Object {
            std::int32_t row = -1;
            std::vector<std::int32_t> pins; // that act on it
            std::int32_t node = 0;          // of the graph: its materials
        };
        std::int32_t solver = -1; // -1: there are none
        std::vector<Object> objects;
        std::vector<std::int32_t> winds; // volumes that blow at them
        bool bodies = false;             // the rigid ones are in their way
    } deformer;
    std::vector<Volume> volumes;
    std::vector<ScenePictureSource> pictures;

    bool hasMeshes() const noexcept { return liquid.isSeen() || deformer.solver >= 0; } // SimulationMeshes
};

// The same graph at any frame of the source: a simulation needs all before the one
// it shows. Any thread.
class SimulationTimeline {
public:
    virtual ~SimulationTimeline() = default;
    virtual SimulationMoment at(std::int64_t sourceFrame) const = 0;
};

// What a container simulates and the frame wanted of it. Plain data, built with the
// scene (SceneRecipeNode::simulation); the GPU side (RenderCore/Simulation) makes
// the state of it.
struct SimulationRecipe {
    struct Look { // the geometry of a rigid object with what it wears
        std::shared_ptr<const SceneRecipe> scene;
        std::vector<std::int32_t> pictures; // of it: rows of SceneRecipe::pictures
    };
    std::shared_ptr<const SimulationTimeline> timeline;
    std::shared_ptr<const SimulationMoment> now; // of the frame wanted: looks, pictures
    std::vector<std::int32_t> pictures;          // of `now`: rows of SceneRecipe::pictures
    std::vector<Look> looks;                     // by SimulationMoment::Rigid::objects, then those of its Deformer
    // Of everything the final simulation depends on, frame and looks aside: the
    // name of its bake (SimulationStore.h).
    std::uint64_t identity = 0;
    std::uint64_t bake = 0; // the one to show: `identity`, or that of a frozen cache
    std::int64_t start = 0;  // frame of the source that is step 0
    std::int32_t last = 0;   // steps to the end
    std::int32_t step = -1;  // wanted; -1 = before the start: nothing
    double framesPerSecond = 24.0;
    std::int32_t substeps = 1;
    // Of the final counts, to be divided by; 1 = the final simulation.
    std::int32_t particleShare = 1;
    std::int32_t voxelShare = 1;
    bool mayCoarsen = false; // rather than fail if the GPU has too little memory: only what is not kept
    std::int32_t node = 0; // the container (not in any hash)

    bool isDraft() const noexcept { return particleShare != 1 || voxelShare != 1; }
    // Of the states on the GPU: drafts have their own.
    std::uint64_t stateKey() const;
    // Of what is seen of it at this frame.
    std::uint64_t hash() const;
};

// A box around what is shown of a simulation at its frame: the grid, and about where
// the particles get to (they are only known on the GPU). False: nothing.
bool simulationBounds(const SceneSimulation& simulation, Vec3* low, Vec3* high);

// The least power of two of which a share of all particles is no more than `most`.
int shareToFit(const SimulationMoment& moment, std::int64_t most);
