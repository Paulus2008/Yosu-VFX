#pragma once

#include <cstdint>

// The nodes inside a Simulation Subnet and the places of their values, in catalog
// order (Effects/Catalog/Library/SimulationEffects.cpp makes the parameters, the
// graph compiler and SimulationStep read them). Metres, seconds, degrees.
enum class SimulationOp : std::uint8_t {
    Subnet,       // the container in the main graph
    Input,        // what is wired into the Scene port of the container
    Output,       // what the container puts out
    Emitter,      // particles
    Spawn,        // particles born of others
    Force,
    Advect,       // the flow of the volume takes them along
    Collision,
    Age,          // what a life does to them
    Merge,        // two particle streams
    VolumeSource, // smoke, heat and fuel
    ParticleSource, // the same, from particles
    VolumeCollision,
    VolumeSolver,
    VolumeFile,   // OpenVDB instead of a solver
    RigidObject,  // meshes that fall and collide
    RigidFracture,
    RigidConstraint,
    RigidForce,
    RigidSolver,
    RigidDebris,  // particles where bodies break and hit
    LiquidSource, // what fills or pours
    LiquidForce,
    LiquidCollision,
    LiquidSolver,
    LiquidSurface, // the mesh round a liquid, and how it looks
    Whitewater,    // spray, foam and bubbles: particles of a liquid
    VolumeMerge,   // two volumes, each of its own
    VolumeUpres,   // a volume again, on finer voxels
    Shockwave,     // a front that runs outwards through a volume
    Ocean,         // a sea of wind waves to the horizon, alone or round a liquid
    Granular,     // sand and snow
    Deformable,   // cloth, a rope, a soft body
    DeformablePin,
    DeformerSolver, // XPBD
    VolumeForce,
    FieldExpression, // what a force, a source or glue asks of every place: computed
    PaintField       // or painted
};

// Outputs of the container: endpoint = node id + output << EffectStack::OutputShift.
enum class SimulationOutput : std::uint8_t { Particles, Volume, Deep, Picture, Depth, Normal, Velocity, Alpha };
inline constexpr int SimulationOutputCount = 8;

namespace SubnetValues {
inline constexpr int Start = 0;     // frames of the source; empty before it
inline constexpr int End = 1;       // holds from here
inline constexpr int Substeps = 2;  // particle steps a frame
// From here on nothing changes the baked simulation.
inline constexpr int Look = 3;
inline constexpr int PreviewParticles = 3; // choice: 1, 1/2, 1/4, 1/8 ... of them
inline constexpr int PreviewVoxels = 4;    // choice: 1, 1/2, 1/4 of the edge
inline constexpr int Unbaked = 5;          // choice: export warns, export bakes
inline constexpr int Track = 6;            // TrackLinkValues
inline constexpr int AutoRebake = 10;
} // namespace SubnetValues

// The switches of the Sim Output: SimulationOutput from Deep on, less Deep.

enum class EmitterShape : std::uint8_t { Point, Box, Sphere, Surface, Inside, Mask };
enum class ParticleLookKind : std::uint8_t { Solid, Soft, Glow };
// How particles look, from the first of these values of an Emitter or Spawn on:
// nothing the simulation depends on.
namespace ParticleLook {
inline constexpr int Kind = 0;
inline constexpr int SizeBirth = 1;
inline constexpr int SizeDeath = 2;
inline constexpr int SizeVariation = 3;
inline constexpr int ColorBirth = 4;
inline constexpr int ColorDeath = 7;
inline constexpr int Opacity = 10;
inline constexpr int FadeIn = 11;
inline constexpr int FadeOut = 12;
inline constexpr int Emission = 13;
inline constexpr int Streak = 14;     // seconds of its motion
inline constexpr int Elongation = 15; // of a disc, 1 = round
inline constexpr int Tint = 16;       // share of the colour it was born with (of the mask)
inline constexpr int Count = 17;
} // namespace ParticleLook
namespace EmitterValues {
inline constexpr int Shape = 0;
inline constexpr int Position = 1;
inline constexpr int Rotation = 4;
inline constexpr int Size = 7;
inline constexpr int Rate = 10; // a second
inline constexpr int Most = 11;
inline constexpr int Life = 12;
inline constexpr int LifeVariation = 13;
inline constexpr int Speed = 14;
inline constexpr int SpeedVariation = 15;
inline constexpr int Direction = 16;
inline constexpr int Spread = 19;
inline constexpr int AlongNormal = 20;
inline constexpr int Inherit = 21;
inline constexpr int Seed = 22;
inline constexpr int Track = 23; // TrackLinkValues
inline constexpr int Look = 27; // ParticleLook
inline constexpr int Count = Look + ParticleLook::Count;
} // namespace EmitterValues

enum class SpawnTrigger : std::uint8_t { Birth, Trail, Collision, Death };
namespace SpawnValues {
inline constexpr int Trigger = 0;
inline constexpr int Amount = 1; // children of an event
inline constexpr int Rate = 2;   // Trail: a second, of every parent
inline constexpr int Most = 3;
inline constexpr int Life = 4;
inline constexpr int LifeVariation = 5;
inline constexpr int Speed = 6;
inline constexpr int SpeedVariation = 7;
inline constexpr int Spread = 8;   // half angle of the cone round the way of the parent
inline constexpr int Inherit = 9;  // share of its velocity
inline constexpr int Impact = 10;  // Collision: slower ones do not count, m / s
inline constexpr int Group = 11;   // of the children, from 1
inline constexpr int Parents = 12; // the group they come from, 0 = all
inline constexpr int KeepParents = 13;
inline constexpr int Seed = 14;
inline constexpr int Look = 15; // ParticleLook
inline constexpr int Count = Look + ParticleLook::Count;
} // namespace SpawnValues

enum class ForceKind : std::uint8_t { Gravity, Wind, Turbulence, Vortex, Attractor, Drag, Neighbours };
namespace ForceValues {
inline constexpr int Kind = 0;
inline constexpr int Strength = 1;
inline constexpr int Direction = 2;
inline constexpr int Position = 5;
inline constexpr int Radius = 8;   // 0 = everywhere
inline constexpr int Response = 9; // how fast a flow takes particles along, 1 / s
inline constexpr int Frequency = 10;
inline constexpr int Octaves = 11;
inline constexpr int Evolution = 12;
inline constexpr int Group = 13; // acts on, 0 = all
inline constexpr int BodySize = 14;    // Air: across, m
inline constexpr int BodyDensity = 15; // Air: kg / m^3
inline constexpr int Air = 8;          // the kind of a ParticleForce after its field
} // namespace ForceValues

namespace AdvectValues {
inline constexpr int Weight = 0;     // share of the flow taken on within 1 / 24 s
inline constexpr int Turbulence = 1; // curl noise blended in, as a share of the flow
inline constexpr int Frequency = 2;
inline constexpr int Group = 3;
} // namespace AdvectValues

// The curves of an Age node are its text (LifeCurves.h).
enum class LifeColor : std::uint8_t { Emitter, Ramp, BlackBody };
namespace AgeValues {
inline constexpr int Group = 0;
inline constexpr int Drag = 1; // 1 / s, times its curve
inline constexpr int Look = 2;
inline constexpr int Color = 2;
inline constexpr int Intensity = 3;
inline constexpr int Temperature = 4; // kelvin, times its curve
inline constexpr int Spin = 5;        // degrees a second, times its curve
inline constexpr int SpinVariation = 6;
inline constexpr int Count = 7;
} // namespace AgeValues

enum class ColliderKind : std::uint8_t { Card, Field, Floor, Depth };
namespace CollisionValues {
inline constexpr int Source = 0; // Geometry, Floor, Depth picture
inline constexpr int Behaviour = 1; // Bounce, Stick, Vanish
inline constexpr int Bounce = 2;
inline constexpr int Friction = 3;
inline constexpr int Radius = 4;
inline constexpr int Floor = 5;
inline constexpr int Thickness = 6;
inline constexpr int Group = 7;
} // namespace CollisionValues

namespace SourceValues {
inline constexpr int Shape = 0; // Box, Sphere, Geometry, Field
inline constexpr int Position = 1;
inline constexpr int Rotation = 4;
inline constexpr int Size = 7;
inline constexpr int Density = 10; // a second
inline constexpr int Temperature = 11;
inline constexpr int Fuel = 12;
inline constexpr int Velocity = 13;
inline constexpr int Softness = 16;
inline constexpr int Noise = 17;
inline constexpr int Expansion = 18; // of the air there, 1 / s: a blast
inline constexpr int Track = 19;     // TrackLinkValues
} // namespace SourceValues

namespace ParticleSourceValues {
inline constexpr int Radius = 0;
inline constexpr int Density = 1; // a second
inline constexpr int Temperature = 2;
inline constexpr int Fuel = 3;
inline constexpr int Velocity = 4; // share of theirs
inline constexpr int Group = 5;
} // namespace ParticleSourceValues

namespace VolumeCollisionValues {
inline constexpr int Offset = 0;    // the surface, metres outwards
inline constexpr int Friction = 1;  // 0 = slips along, 1 = sticks (no-slip)
inline constexpr int Push = 2;      // share of the motion of the geometry
inline constexpr int Edge = 3;      // more vorticity confinement next to it
inline constexpr int Count = 4;
} // namespace VolumeCollisionValues

// How a volume looks, from the first of these values of a solver or a file on.
namespace VolumeLook {
inline constexpr int SmokeColor = 0;
inline constexpr int Thickness = 3; // absorption, 1 / m at density 1
inline constexpr int Shadow = 4;    // on itself
inline constexpr int Fire = 5;
inline constexpr int FireTemperature = 6; // kelvin at temperature 1
inline constexpr int ObjectShadow = 7;    // on everything else
inline constexpr int Absorption = 8;      // how much of each colour the shadows take
inline constexpr int Scattering = 11;     // share of the light that goes on after it was scattered
inline constexpr int Forward = 12;        // anisotropy of the lobe along the light,
inline constexpr int Backward = 13;       // of the one back to it,
inline constexpr int BackShare = 14;      // and how much of all that one has
inline constexpr int SkyShadow = 15;      // how much of the sky the smoke hides from itself
inline constexpr int HeatLight = 16;      // brightness of fire: temperature to this power, 0 = as bright at any
inline constexpr int Count = 17;
} // namespace VolumeLook

namespace SolverValues {
inline constexpr int Centre = 0;
inline constexpr int Size = 3;
inline constexpr int Resolution = 6; // choice, see SimulationResolutions
inline constexpr int Substeps = 7;
inline constexpr int Dissipation = 8;
inline constexpr int Cooling = 9;
inline constexpr int Buoyancy = 10;
inline constexpr int Weight = 11;
inline constexpr int Vorticity = 12;
inline constexpr int Turbulence = 13;
inline constexpr int TurbulenceFrequency = 14;
inline constexpr int Burn = 15;
inline constexpr int Heat = 16;
inline constexpr int Soot = 17;
inline constexpr int Wind = 18;
inline constexpr int Iterations = 21;
inline constexpr int Floor = 22;
inline constexpr int Expand = 23; // smoke may leave the size
inline constexpr int Push = 24;   // on rigid bodies, x what the air does
inline constexpr int Look = 25;   // VolumeLook
inline constexpr int Count = Look + VolumeLook::Count;
} // namespace SolverValues

namespace ShockwaveValues {
inline constexpr int Position = 0;
inline constexpr int Start = 3;    // seconds since the start of the simulation
inline constexpr int Speed = 4;    // of the front, m / s
inline constexpr int Strength = 5; // speed of the air in it at first, m / s
inline constexpr int Width = 6;
inline constexpr int Reach = 7;    // it is gone there
inline constexpr int Count = 8;
} // namespace ShockwaveValues

namespace UpresValues {
inline constexpr int Finer = 0; // choice, see UpresFactors
inline constexpr int Turbulence = 1; // of the detail, share of the speed there
inline constexpr int Octaves = 2;
inline constexpr int Roughness = 3; // strength of an octave to that before
inline constexpr int Evolution = 4; // how fast the detail changes
inline constexpr int Keep = 5;      // how closely it follows the coarse shape
inline constexpr int Look = 6;      // VolumeLook
inline constexpr int Count = Look + VolumeLook::Count;
} // namespace UpresValues
inline constexpr int UpresFactors[] = {2, 4, 8};

namespace VolumeFileValues {
inline constexpr int Offset = 0; // of its frame numbers
inline constexpr int Scale = 1;  // metres of a unit of the file
inline constexpr int Position = 2;
inline constexpr int Density = 5; // factors
inline constexpr int Temperature = 6;
inline constexpr int Flames = 7;
inline constexpr int Velocity = 8;
inline constexpr int Resolution = 9; // the most voxels: SimulationResolutions
inline constexpr int Look = 10;      // VolumeLook
inline constexpr int Count = Look + VolumeLook::Count;
} // namespace VolumeFileValues

enum class RigidMotionKind : std::uint8_t { Active, Static, Animated };
enum class RigidShapeKind : std::uint8_t { Automatic, Hull, Box, Sphere, Triangles, Decomposed };
namespace RigidObjectValues {
inline constexpr int Kind = 0;
inline constexpr int Packed = 1; // one body, or one of every part
inline constexpr int Shape = 2;  // it collides with
inline constexpr int MassBy = 3; // density, mass
inline constexpr int Density = 4;
inline constexpr int Mass = 5; // of a body
inline constexpr int Friction = 6;
inline constexpr int Bounce = 7;
inline constexpr int LinearDamping = 8;
inline constexpr int AngularDamping = 9;
inline constexpr int Velocity = 10;
inline constexpr int Spin = 13;    // degrees / s
inline constexpr int Start = 16;   // awake, asleep until touched
inline constexpr int Release = 17; // steps it follows its animation for
inline constexpr int Group = 18;   // from 1
inline constexpr int Count = 19;
} // namespace RigidObjectValues

namespace FractureValues {
inline constexpr int When = 0; // before the start, on impact
inline constexpr int Pieces = 1;
inline constexpr int Pattern = 2; // even, round the focus
inline constexpr int Focus = 3;   // on impact: where it was hit
inline constexpr int Spread = 6;
inline constexpr int Clusters = 7;
inline constexpr int Splinters = 8;
inline constexpr int Threshold = 9;     // N s, on impact
inline constexpr int ChunkImpulse = 10; // N s
inline constexpr int UvScale = 11;
inline constexpr int Seed = 12;
inline constexpr int Group = 13; // acts on, 0 = all
inline constexpr int Look = 14;
inline constexpr int Own = 14; // the inside has a material of its own
inline constexpr int Color = 15;
inline constexpr int Roughness = 18;
inline constexpr int Metallic = 19;
inline constexpr int Count = 20;
} // namespace FractureValues

enum class RigidJointKind : std::uint8_t { Glue, Hinge, Spring, Slider };
namespace RigidConstraintValues {
inline constexpr int Kind = 0;
inline constexpr int Connect = 1; // neighbours, another group, the world
inline constexpr int Group = 2;   // acts on, 0 = all
inline constexpr int Other = 3;
inline constexpr int Where = 4; // centre of the object, a point
inline constexpr int Point = 5;
inline constexpr int Axis = 8;
inline constexpr int BreakImpulse = 11; // N s, 0 = never
inline constexpr int BreakForce = 12;   // N, 0 = never
inline constexpr int Radius = 13;       // Glue: how far a hit reaches
inline constexpr int Frequency = 14;    // Spring, Hz
inline constexpr int Damping = 15;
inline constexpr int Low = 16; // degrees or metres; both 0: free
inline constexpr int High = 17;
inline constexpr int Count = 18;
} // namespace RigidConstraintValues

// The last kind of every force node: what the field wired to it says.
constexpr int fieldKindOf(SimulationOp op) noexcept { return op == SimulationOp::Force || op == SimulationOp::RigidForce ? 7 : 6; }
namespace FieldExpressionValues {
inline constexpr int A = 0; // the names a, b and c in it
inline constexpr int Count = 3;
} // namespace FieldExpressionValues
namespace PaintFieldValues {
inline constexpr int Paints = 0; // an amount, a direction: that of the brush
inline constexpr int Centre = 1;
inline constexpr int Size = 4;
inline constexpr int Resolution = 7; // of the longest edge: PaintResolutions
// From here on the brush: nothing painted depends on it.
inline constexpr int Brush = 8;
inline constexpr int Radius = 8;
inline constexpr int Strength = 9;
inline constexpr int Softness = 10;
inline constexpr int Erase = 11;
inline constexpr int Count = 12;
} // namespace PaintFieldValues
inline constexpr int PaintResolutions[] = {32, 64, 128, 256};

// Those of ForceValues first; one more kind.
namespace RigidForceValues {
inline constexpr int Explosion = 6; // ForceKind
inline constexpr int From = 14;     // step it begins with
inline constexpr int Frames = 15;   // it lasts
inline constexpr int Count = 16;
} // namespace RigidForceValues

namespace RigidSolverValues {
inline constexpr int Gravity = 0;
inline constexpr int Ground = 3;
inline constexpr int Height = 4;
inline constexpr int Friction = 5;
inline constexpr int Bounce = 6;
inline constexpr int Substeps = 7;
inline constexpr int VelocityIterations = 8;
inline constexpr int PositionIterations = 9;
inline constexpr int Sleeping = 10;
inline constexpr int Count = 11;
} // namespace RigidSolverValues

enum class DebrisTrigger : std::uint8_t { Breaks, Impacts, Both };
namespace RigidDebrisValues {
inline constexpr int Trigger = 0;
inline constexpr int Amount = 1; // particles of an event
inline constexpr int Impulse = 2; // N s, less does not count
inline constexpr int Most = 3;
inline constexpr int Life = 4;
inline constexpr int LifeVariation = 5;
inline constexpr int Speed = 6;
inline constexpr int SpeedVariation = 7;
inline constexpr int Spread = 8;
inline constexpr int Inherit = 9; // share of the velocity there
inline constexpr int Seed = 10;
inline constexpr int Group = 11; // of the bodies, 0 = all
inline constexpr int Look = 12;  // ParticleLook
inline constexpr int Count = Look + ParticleLook::Count;
} // namespace RigidDebrisValues

enum class LiquidShape : std::uint8_t { Box, Sphere, Nozzle, Geometry, Sea }; // the last one of an Ocean
namespace LiquidSourceValues {
inline constexpr int Shape = 0;
inline constexpr int Mode = 1; // fills once, pours
inline constexpr int Active = 2; // Pours: while it is on
inline constexpr int Position = 3;
inline constexpr int Rotation = 6;
inline constexpr int Size = 9;
inline constexpr int Velocity = 12; // in the space of the source, m / s
inline constexpr int Inherit = 15;
inline constexpr int Track = 16; // TrackLinkValues
inline constexpr int Count = 20;
} // namespace LiquidSourceValues

enum class LiquidWalls : std::uint8_t { Closed, OpenTop, Floor, Open };
namespace LiquidSolverValues {
inline constexpr int Centre = 0;
inline constexpr int Size = 3;
inline constexpr int Separation = 6; // of the particles, metres
inline constexpr int Scale = 7;      // voxel / separation
inline constexpr int Substeps = 8;   // at least
inline constexpr int Band = 9;       // voxels below the surface with particles, 0 = everywhere
inline constexpr int Gravity = 10;
inline constexpr int Flip = 13;      // 1 = FLIP, 0 = APIC
inline constexpr int Viscosity = 14; // Pa s
inline constexpr int Tension = 15;   // N / m
inline constexpr int Density = 16;   // kg / m^3
inline constexpr int Vorticity = 17;
inline constexpr int Walls = 18;     // LiquidWalls
inline constexpr int Spacing = 19;   // keeps particles apart, so the volume stays
inline constexpr int Push = 20;      // on rigid bodies, x what the liquid does
inline constexpr int Count = 21;
} // namespace LiquidSolverValues

namespace LiquidSurfaceValues {
inline constexpr int Detail = 0;    // choice: cells of the mesh a voxel: 1, 2
inline constexpr int Radius = 1;    // of a particle's influence, voxels
inline constexpr int Stretch = 2;   // along the surface (anisotropic kernels)
inline constexpr int Smoothing = 3; // rounds
inline constexpr int Look = 4;
inline constexpr int Color = 4;     // of white light after `Depth`
inline constexpr int Depth = 7;     // metres
inline constexpr int Refraction = 8; // index
inline constexpr int Roughness = 9;
inline constexpr int Foam = 10;     // on steep, fast water
inline constexpr int Ripples = 11;  // waves too small for the mesh
inline constexpr int Scatter = 12;  // 1 / m: how much light turns in it
inline constexpr int Count = 13;
} // namespace LiquidSurfaceValues

inline constexpr int OceanWaveCounts[] = {128, 256, 512}; // along an edge
inline constexpr int OceanCellCounts[] = {128, 256, 512};
namespace OceanValues {
inline constexpr int Centre = 0;    // y: the level of the sea
inline constexpr int WindSpeed = 3; // m / s, 10 m above it
inline constexpr int Direction = 4; // towards, degrees from x to z
inline constexpr int Fetch = 5;     // km the wind has blown over
inline constexpr int Swell = 6;     // long waves that go one way
inline constexpr int Choppiness = 7;
inline constexpr int FoamCusp = 8;  // foam where water is pressed together to less than that
inline constexpr int Patch = 9;     // metres: longer waves there are not
inline constexpr int Waves = 10;    // choice: OceanWaveCounts
inline constexpr int Seed = 11;
inline constexpr int Cell = 12;     // of the mesh in the middle, metres
inline constexpr int Cells = 13;    // choice: OceanCellCounts
inline constexpr int Extent = 14;   // km
inline constexpr int Blend = 15;    // metres within a liquid that belong to both
inline constexpr int Variation = 16; // 1: its squares of waves are nowhere seen to repeat, and gusts go over it
inline constexpr int Time = 17;     // seconds the sea is ahead of its container
inline constexpr int Count = 18;
} // namespace OceanValues

namespace WhitewaterValues {
inline constexpr int Amount = 0;    // births a second of a liquid particle at its wildest
inline constexpr int Spray = 1;     // shares of the three
inline constexpr int Foam = 2;
inline constexpr int Bubbles = 3;
inline constexpr int Weber = 4;     // critical: less stays together
inline constexpr int Curvature = 5; // of crests, 1 / m, that count in full
inline constexpr int TrappedAir = 6; // difference of speed over a voxel that counts in full, m / s
inline constexpr int Slowest = 7;   // m / s
inline constexpr int Fastest = 8;
inline constexpr int Most = 9;
inline constexpr int Life = 10;
inline constexpr int LifeVariation = 11;
inline constexpr int Drag = 12;     // spray, 1 / s
inline constexpr int Buoyancy = 13; // bubbles, of gravity
inline constexpr int Seed = 14;
inline constexpr int Look = 15; // ParticleLook
inline constexpr int Count = Look + ParticleLook::Count;
} // namespace WhitewaterValues

// The numbers a material is made of: Simulation/SimulationStep.cpp, grainsOf().
enum class GrainMaterial : std::uint8_t { Sand, Snow };
namespace GranularSolverValues {
inline constexpr int Material = 0;
inline constexpr int Centre = 1;
inline constexpr int Size = 4;
inline constexpr int Separation = 7; // of the grains, metres; a voxel has two of them along an edge
inline constexpr int Most = 8;
inline constexpr int Walls = 9;      // LiquidWalls
inline constexpr int Gravity = 10;
inline constexpr int Density = 13;   // of the heap, kg / m^3
inline constexpr int Stiffness = 14; // Young's modulus, Pa
inline constexpr int Friction = 15;  // angle, degrees
inline constexpr int Cohesion = 16;  // of wet sand, Pa
inline constexpr int Compression = 17; // of snow: what it bears before it is packed
inline constexpr int Stretch = 18;   // and before it breaks
inline constexpr int Hardening = 19;
inline constexpr int Push = 20;      // on rigid bodies, x what the grains do
inline constexpr int Seed = 21;
inline constexpr int Look = 22;      // ParticleLook
inline constexpr int Count = Look + ParticleLook::Count;
} // namespace GranularSolverValues

// Cloth, ropes and soft bodies: Simulation/Deformable/DeformableModel.h.
enum class DeformableKind : std::uint8_t { Cloth, Rope, Solid };
namespace DeformableValues {
inline constexpr int Kind = 0;
inline constexpr int Detail = 1;    // about the length of an edge, metres
inline constexpr int Sheet = 2;     // cloth, kg / m^2
inline constexpr int Line = 3;      // rope, kg / m
inline constexpr int Density = 4;   // solid, kg / m^3
inline constexpr int Thickness = 5; // of cloth, and how far off the others stay
inline constexpr int Radius = 6;    // of a rope
inline constexpr int Stretch = 7;   // cloth, N / m
inline constexpr int Bend = 8;      // cloth, N m
inline constexpr int Pull = 9;      // rope, N: what would make it twice as long
inline constexpr int RopeBend = 10; // N m^2
inline constexpr int RopeTwist = 11;
inline constexpr int Tear = 12;     // N; 0: never
inline constexpr int Young = 13;    // solid, Pa
inline constexpr int Poisson = 14;
inline constexpr int Damping = 15;  // 1 / s
inline constexpr int Friction = 16;
inline constexpr int Drag = 17;     // x what air does
inline constexpr int From = 18;     // rope
inline constexpr int To = 21;
inline constexpr int Length = 24;   // 0: just as long as it has to be
inline constexpr int Velocity = 25;
inline constexpr int Group = 28;    // from 1
inline constexpr int Look = 29;
inline constexpr int Color = 29;    // rope
inline constexpr int Roughness = 32;
inline constexpr int Count = 33;
} // namespace DeformableValues

enum class DeformablePinPlace : std::uint8_t { Sphere, Box, Start, End }; // the last two of a rope
enum class DeformablePinTo : std::uint8_t { World, Geometry, Body };
namespace DeformablePinValues {
inline constexpr int Place = 0;
inline constexpr int Position = 1;
inline constexpr int Size = 4;
inline constexpr int To = 7;
inline constexpr int Clamp = 8;    // also how a rope is turned
inline constexpr int Move = 9;     // from here on it may change
inline constexpr int Turn = 12;    // round Position, degrees
inline constexpr int Holds = 15;   // else it has let go
inline constexpr int Group = 16;   // acts on, 0 = all
inline constexpr int Count = 17;
} // namespace DeformablePinValues

namespace DeformerSolverValues {
inline constexpr int Gravity = 0;
inline constexpr int Substeps = 3;
inline constexpr int Wind = 4;     // m / s, on top of that of a volume
inline constexpr int Gusts = 7;    // share of it
inline constexpr int GustSize = 8; // metres
inline constexpr int Flow = 9;     // x what the volume does
inline constexpr int Ground = 10;
inline constexpr int Height = 11;
inline constexpr int Friction = 12;
inline constexpr int Collide = 13; // with themselves and each other
inline constexpr int Push = 14;    // on rigid bodies
inline constexpr int Count = 15;
} // namespace DeformerSolverValues

// Where the look starts in the values of a node, and the seed of its variations.
inline constexpr int particleLookOf(SimulationOp op) {
    return op == SimulationOp::Spawn         ? SpawnValues::Look
           : op == SimulationOp::RigidDebris ? RigidDebrisValues::Look
           : op == SimulationOp::Whitewater  ? WhitewaterValues::Look
           : op == SimulationOp::Granular    ? GranularSolverValues::Look
                                             : EmitterValues::Look;
}
inline constexpr int particleSeedOf(SimulationOp op) {
    return op == SimulationOp::Spawn         ? SpawnValues::Seed
           : op == SimulationOp::RigidDebris ? RigidDebrisValues::Seed
           : op == SimulationOp::Whitewater  ? WhitewaterValues::Seed
           : op == SimulationOp::Granular    ? GranularSolverValues::Seed
                                             : EmitterValues::Seed;
}
inline constexpr int particleMostOf(SimulationOp op) {
    return op == SimulationOp::Spawn         ? SpawnValues::Most
           : op == SimulationOp::RigidDebris ? RigidDebrisValues::Most
           : op == SimulationOp::Whitewater  ? WhitewaterValues::Most
           : op == SimulationOp::Granular    ? GranularSolverValues::Most
                                             : EmitterValues::Most;
}
inline constexpr int volumeLookOf(SimulationOp op) {
    return op == SimulationOp::VolumeFile ? VolumeFileValues::Look : op == SimulationOp::VolumeUpres ? UpresValues::Look : SolverValues::Look;
}

// Voxels along the longest edge, by the choice of the solver.
inline constexpr int SimulationResolutions[] = {128, 192, 256, 320, 384, 512, 768, 1024};
inline constexpr int MostSimulationVolumes = 6; // of a container: Shaders/particles.comp has as many
// Of a system: what a number of the interface still counts well. How many there are in
// the end is a matter of the drive (RenderCore/Particles/ParticlePager.h).
inline constexpr int MostParticles = 1'000'000'000;
// Of all systems of a draft: the viewer keeps them on the GPU.
inline constexpr int MostDraftParticles = 1 << 23;
