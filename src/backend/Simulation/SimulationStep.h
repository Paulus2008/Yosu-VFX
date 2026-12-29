#pragma once

#include "SignedDistance.h"
#include "SimulationFrame.h"
#include "SimulationRecipe.h"

#include "backend/Simulation/Deformable/DeformableModel.h"

#include "backend/Scene3D/Import/SceneAssetCache.h"
#include "backend/Simulation/Rigid/RigidFrame.h"

#include <array>
#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

// The blocks of one frame of a simulation as its shaders read them (std430,
// Shaders/Simulation/simulation.glsl; checked by static_assert).

struct EmitterRecord {
    static constexpr int DragSamples = 64;
    static constexpr int Cracks = 6; // besides EmitterShape
    float world[16];
    float before[16];   // a frame earlier
    float shape[4];     // size; EmitterShape or Cracks. A spawn: SpawnTrigger, amount, rate, least impact
    float direction[4]; // unit, in the space of the emitter; speed
    float spread[4];    // cosine of the half angle, speed variation, along the normal, inherited motion
    float life[4];      // seconds, variation, width / height of the mask, drag (1 / s)
    std::int32_t source[4]; // first triangle, triangles, FieldRecord, seed
    float drag[DragSamples]; // over the life: factor of all drag
};
static_assert(sizeof(EmitterRecord) == 464, "std430 layout of EmitterRecord");

struct ForceRecord {
    float position[4];  // radius (0: everywhere)
    float direction[4]; // unit; strength
    float shape[4];     // response, frequency, time of the noise, unused
    std::int32_t kind[4]; // ForceKind or one of these, octaves; Crowd: which table; Flow: which volume; Field: FieldRecord, volume it reads or -1
    static constexpr std::int32_t Flow = 6;  // of a volume
    static constexpr std::int32_t Crowd = 7; // of the particles nearby
    static constexpr std::int32_t Air = 9;   // drag as the square of the speed; response: 1 / m
    static constexpr std::int32_t Field = 8; // with a response the speed of a flow, else an acceleration
};
static_assert(sizeof(ForceRecord) == 64, "std430 layout of ForceRecord");
ForceRecord forceRecordOf(const SimulationRow& row); // all force nodes, VolumeAdvect

struct ColliderRecord {
    float world[16];   // of its space; Depth: the camera
    float inverse[16]; // Depth: world to clip
    float before[16];  // a frame earlier
    float shape[4];    // Card: half its size; Floor: height; Depth: slopes of the view; a body: the centre of its mass
    float surface[4];  // bounce, friction, radius, thickness of a depth picture; in a volume: VolumeCollisionValues
    std::int32_t kind[4]; // ColliderKind, behaviour (of a body for liquids and grains: whose, from 1 on), FieldRecord, that a frame earlier (-1: the same shape)
};
static_assert(sizeof(ColliderRecord) == 240, "std430 layout of ColliderRecord");

struct SourceRecord {
    static constexpr float Front = 3.0F; // shape[3]
    static constexpr float Field = 4.0F; // a box, within it as much as the field in kind[0] says
    float inverse[16]; // world to its space
    float before[16];
    float world[16];
    float shape[4];    // size; 0 box, 1 sphere, 2 field, 3 a front: strength, width, reach
    float amounts[4];  // density, temperature, fuel (a second); softness. A front: start, speed
    float velocity[4]; // noise
    std::int32_t kind[4]; // FieldRecord; a float: expansion, 1 / s
};
static_assert(sizeof(SourceRecord) == 256, "std430 layout of SourceRecord");

struct FieldRecord { // of a surface or a SimulationField
    enum Kind : std::int32_t { Distance, Painted, PaintedVector, Computed };
    float origin[4];      // cell; Computed: the values of a, b and c
    std::int32_t size[4]; // first value
    std::int32_t kind[4]; // Kind; Computed: numbers of the program, 1: it gives a vector
};
static_assert(sizeof(FieldRecord) == 48, "std430 layout of FieldRecord");

struct PinRecord { // Shaders/Simulation/deform.glsl
    enum Kind : std::int32_t { Off, Fixed, Body };
    float before[16]; // from where a point starts to where it is held, a frame earlier
    float now[16];
    float turnBefore[4];
    float turnNow[4];
    std::int32_t kind[4]; // Kind; whose body, from 1 on; how many points hold it
};
static_assert(sizeof(PinRecord) == 176, "std430 layout of PinRecord");

// A rigid body as what bends feels it, and as it gives way to that (Shaders/Simulation/deform.glsl).
struct BodyRecord {
    float centre[4];     // of its mass; 1 / mass, 0: it does not give way
    float travel[4];     // of that in the frame; x what it feels
    float spin[4];       // the same of its turn, rad
    float turnBefore[4]; // a frame earlier
    float turnNow[4];
    float inertia[3][4]; // 1 / that, in the world
    std::int32_t key[4]; // which one it is, whatever its row
};
static_assert(sizeof(BodyRecord) == 144, "std430 layout of BodyRecord");

// A surface particles come from and bounce off: its triangles with the running sum
// of their areas, and the distance to it.
struct SimulationSurface {
    std::uint64_t key = 0;
    // 12 a triangle: a, sum of the areas up to it; b, 0; c, 0. Of cracks 12 each: its
    // middle, the same sum; its normal times its side, 0; its velocity, 0.
    std::vector<float> triangles;
    float area() const noexcept { return triangles.empty() ? 0.0F : triangles[triangles.size() - 9]; } // all of it
    SignedDistance distance;      // empty: only cards; of a SimulationField its numbers
};
using SurfaceHandle = std::shared_ptr<const SimulationSurface>;

struct SimulationStep {
    struct System {
        std::int32_t capacity = 0;
        float rate = 0.0F; // a second
        std::int32_t firstForce = 0;
        std::int32_t forces = 0;
        std::int32_t firstCollider = 0;
        std::int32_t colliders = 0;
        std::int32_t mask = -1;  // rows of the pictures of the moment
        std::int32_t depth = -1;
        std::int32_t parent = -1; // a system before this one: its particles are born of those
        bool traced = false;      // others need its way: spawns, injections
        bool flows = false;       // a volume acts on it
        bool crowded = false;     // its neighbours act on it
    };
    struct Injection { // of one system into the volume
        std::int32_t system = 0;
        float radius = 0.0F;
        float amounts[4] = {}; // density, temperature, fuel; share of the velocity
    };
    std::vector<System> systems; // parallel to emitters
    std::vector<EmitterRecord> emitters;
    std::vector<ForceRecord> forces;
    std::vector<ColliderRecord> colliders; // those of the systems, then those of the volumes
    std::vector<FieldRecord> fields;
    std::vector<SurfaceHandle> surfaces; // the fields point into them, one after the other
    struct Volume {
        std::vector<float> solver; // SolverValues, with a guide UpresValues; empty: a file
        std::int32_t guide = -1;   // the coarse volume it follows: one before it
        std::int32_t firstSource = 0;
        std::int32_t sources = 0;
        std::int32_t firstForce = 0;
        std::int32_t forces = 0;
        std::int32_t firstObstacle = 0;
        std::int32_t obstacles = 0;
        std::vector<Injection> injections;
        // As a file has it, nothing is solved: which one, and how to read it. A state that
        // holds it already needs no reading. Null from `load`: it cannot be read.
        std::uint64_t file = 0;
        std::function<std::shared_ptr<const VolumeFrame>()> load;
    };
    std::vector<Volume> volumes;
    std::vector<SourceRecord> sources; // of one volume after the other
    std::int32_t crowds = 0; // forces between particles, each with a table of its own
    struct Matter { // LiquidShape in shape[3] of its emitters, their velocity in direction
        std::vector<float> solver; // empty: there is none
        std::int32_t firstSource = 0; // of `emitters`, behind those of the systems
        std::int32_t firstForce = 0;
        std::int32_t forces = 0;
        std::int32_t firstCollider = 0; // surface[]: VolumeCollisionValues
        std::int32_t colliders = 0;
        std::vector<bool> once; // by source: it fills only when the first step begins
        double room = 0.0;      // m^3 the sources take up at most, in the first step
        double pour = 0.0;      // and those that go on
        double skin = 0.0;      // m^2 round them, no less
    };
    struct Liquid : Matter {
        std::int32_t whitewater = -1; // system
        std::vector<float> ocean;     // OceanValues; empty: there is none
    } liquid;
    struct Grains : Matter {
        SimulationGrid grid;
        std::int32_t unused[3] = {}; // nodes past the upper rim that only fill up blocks
        std::int32_t system = -1; // the particles that show them; its emitter holds what they are made of
        std::int32_t bodies = 0;  // of the colliders: kind[1] says whose they are, from 1 on
    } grains;
    struct Deformer { // cloth, ropes and soft bodies
        std::vector<float> solver;   // DeformerSolverValues; empty: there is none
        DeformableModelHandle model; // the same one for all steps
        std::vector<PinRecord> pins; // by DeformableModel::pins
        std::int32_t firstCollider = 0;
        std::int32_t colliders = 0;
        std::vector<BodyRecord> bodies; // of the rigid frame, empty: none
        std::vector<std::int32_t> winds; // volumes
        std::int32_t wind = -1;          // of `fields`: more of it
    } deformer;
};

// The domain of a solver, only parts of which have memory; that of a file is known to who
// reads it (VolumeFile.h).
SimulationGrid gridOf(const SimulationRow& solver, int voxelShare);
// Of all volumes; empty for files.
std::vector<SimulationGrid> volumeGridsOf(const SimulationMoment& moment, int voxelShare);
// Whole blocks of 8^3 cells; empty without a liquid.
SimulationGrid liquidGridOf(const SimulationMoment& moment, int voxelShare);
// Those of them within its walls (LiquidSolverValues), from the lower corner on.
std::array<std::int32_t, 3> liquidCellsOf(const std::vector<float>& solver, float voxel);

// The cells of `grid` round what an emitter of a liquid or of grains fills, from `first` up
// to before `last`; false: none.
bool cellsRound(const SimulationStep& step, std::size_t emitter, const SimulationGrid& grid, std::array<std::int32_t, 3>* first, std::array<std::int32_t, 3>* last);

// Turns moments into steps. Surfaces are made once for a shape, wherever it moves.
class SimulationStepper final {
public:
    // `assets`: files of meshes; outlives this.
    SimulationStepper(SceneAssetCache& assets, const SceneImportOptions& import) : assets_(assets), import_(import) {}

    // `before`: the moment a frame earlier (null: nothing moves). `aspect`: width /
    // height of the depth picture and the mask. `bodies`: the rigid ones at this step
    // (null: none), whose cracks and impacts give off debris.
    SimulationStep step(const SimulationRecipe& recipe, const SimulationMoment& moment, const SimulationMoment* before, float aspect, const RigidFrame* bodies);

private:
    struct Geometry {
        SurfaceHandle surface; // null: nothing
        Mat4 world;            // of the surface
        struct Card {
            Mat4 world;
            float halfWidth = 0.5F;
        };
        std::vector<Card> cards;
    };
    Geometry geometryOf(const std::shared_ptr<const SceneRecipe>& recipe);
    std::int32_t field(const SurfaceHandle& surface, SimulationStep* step) const;
    // The field wired to a row; -1: none, or it says nothing.
    std::int32_t fieldOf(const SimulationMoment& moment, std::int32_t row, SimulationStep* step) const;
    bool addForce(const SimulationMoment& moment, std::int32_t row, SimulationStep* step) const; // false: it has nothing to say
    // Of a piece of a body, at rest.
    SurfaceHandle surfaceOf(const RigidSolid& solid, std::size_t piece);
    // Sources, forces and obstacles; `rim`: between the first two what else fills it.
    void addMatter(const SimulationMoment::Matter& from, const SimulationMoment& moment, const SimulationMoment* before, float aspect, const RigidFrame* bodies, double frame,
                   const std::function<void()>& rim, SimulationStep::Matter* out, SimulationStep* step);
    void addSea(const SimulationMoment& moment, SimulationStep* step);
    void addGrains(const SimulationRecipe& recipe, const SimulationMoment& moment, const SimulationMoment* before, float aspect, const RigidFrame* bodies, SimulationStep* step);
    void addBodies(const RigidFrame& bodies, double frame, SimulationStep* step);
    void addColliders(const SimulationRow& row, const SimulationRow* before, float aspect, SimulationStep* step);
    void addDeformer(const SimulationRecipe& recipe, const SimulationMoment& moment, const SimulationMoment* before, const RigidFrame* bodies, SimulationStep* step);
    DeformableModelHandle modelOf(const SimulationRecipe& recipe, const RigidFrame* bodies);
    EmitterRecord debris(const SimulationRecipe& recipe, const SimulationMoment& moment, const SimulationRow& row, const RigidFrame* bodies, SimulationStep::System* system,
                         SimulationStep* step) const;
    EmitterRecord emitter(const SimulationRow& row, const SimulationRow* before, float aspect, SimulationStep::System* system, SimulationStep* step);

    SceneAssetCache& assets_;
    SceneImportOptions import_;
    std::vector<SurfaceHandle> surfaces_; // the last ones used, front = oldest
    std::vector<SurfaceHandle> pieces_;   // the same of rigid bodies
    std::vector<std::pair<std::uint64_t, DeformableModelHandle>> models_; // the same, by SimulationRecipe::stateKey()
};
