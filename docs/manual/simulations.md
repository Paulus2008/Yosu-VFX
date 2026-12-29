## Simulations

A **Simulation Subnet** is a container: outside a node with several outputs, inside a graph of its own. A double-click opens it, **◀ Clip Graph** leads back. A new container already contains Sim Input, ParticleEmitter and Sim Output.

```text
in the clip graph:   Mesh 3D ──Scene──> Simulation Subnet ──Particles, Volume──> Merge 3D ──> Render 3D
                                                          ├─Deep Stream──> DeepMerge
                                                          └─rgba, depth.Z, normal.XYZ, velocity.XY, Alpha──> Merge, Shuffle, Glow …
in the container:    ParticleEmitter ──> ParticleForce ──> ParticleCollision ──> Sim Output
                     VolumeSource ──> VolumeSolver ──> VolumeUpres ─────────────> Sim Output
                     Deformable ──> DeformerPin ──> XPBDDeformerSolver ─────────> Sim Output
                     FieldExpression or PaintField ──> input Field of a force or source
```

| Node | Task |
| --- | --- |
| **Simulation Subnet** | start and end (source frames of the clip), particle substeps, size of the preview, behavior without a bake. Inputs: Scene (geometry for the inside), 3D Track (moves all emitters and sources without a tracker of their own), Camera & Lights (for the picture outputs; open = default camera) |
| **Sim Input** | the scene that hangs on the container outside |
| **Sim Output** | collects particles, volumes, rigid bodies, liquid and deformables; switches for the picture outputs. What is not wired here or switched off has no port outside |
| **ParticleEmitter** | point, box, sphere, surface or inside of geometry (Mesh 3D, Text 3D, cards), mask (roto). Look: spheres, soft discs, additive glow |
| **ParticleForce** | gravity, wind, turbulence (3D curl noise), vortex, attractor, drag, *Air* (air resistance by size and density: sparks fly far, ash stays) |
| **ParticleCollision** | geometry, floor or `depth.Z` of a camera; bounce, stick, disappear |
| **ParticleMerge** | two particle streams |
| **ParticleSpawn** | children per particle: at birth, continuously (trail), on impact or at the end of life; budget, group, cone, inherited velocity |
| **ParticleAge** | curves over life: size, opacity, rotation, drag, color ramp or temperature |
| **VolumeAdvect** | particles flow with smoke and fire (*Advection Weight*, *Turbulence Blend*) |
| **VolumeSource** | density, temperature, fuel and velocity from box, sphere or geometry; several sources in a row |
| **ParticleVolumeSource** | particles give off density, temperature, fuel and velocity |
| **VolumeCollision** | geometry as an obstacle for smoke, at rest or moving |
| **OpenVDB Import** | `.vdb` files and sequences as a volume |
| **RBD Object** | Mesh 3D, Text 3D, USD or cards as rigid bodies: *Active*, *Static* or *Animated*. *Packed* makes every part (letter, mesh of a file) a body of its own |
| **Voronoi Fracture** | breaks the bodies before it into closed, convex pieces, at once or on impact; clusters, fine splinters, a material of its own inside |
| **RBD Constraint** | glue, hinge, spring or slider, between neighbors, groups or to the world; breaks from *Break Impulse* or *Break Force* on |
| **RBD Force** | like ParticleForce, plus *Explosion* |
| **RBD Solver** | computes with Jolt Physics, the same in every run; floor, substeps, accuracy |
| **RBD Debris** | dust and sparks from cracks and impacts as particles |
| **VolumeSolver** | sparse grid with 128 to 1024 voxels at the longest edge (only occupied blocks of 8³ cost memory, *Grow Beyond Size* lets them grow up to three times), MacCormack advection, vorticity confinement, combustion, multiple scattering; *Smoke Dissipation*, *Cooling Rate* and *Buoyancy Lift* can be animated singly |
| **VolumeUpres** | computes the same smoke 2×, 4× or 8× finer and adds small eddies; the shape of the coarse simulation stays |
| **VolumeMerge** | up to six volumes in one container, each with its own grid and look |
| **VolumeForce** | like ParticleForce, for the air of a VolumeSolver |
| **Shockwave** | pressure front from a point: pushes smoke and fire away and throws rigid bodies |
| **LiquidSource** | fills box, sphere, nozzle or the inside of Mesh 3D and Text 3D: once (*Fill Once*) or continuously (*Pour*, a jet with *Initial Velocity*) |
| **LiquidForce** | like ParticleForce, for liquid |
| **LiquidCollision** | geometry at rest or moving that the liquid flows around |
| **LiquidSolver** | FLIP/APIC on the grid: *Particle Separation*, *Voxel Scale*, *Least Sub-Steps*, *Narrow-Band Width*, viscosity, surface tension, eddies, walls. Input *Rigid Bodies* for the bodies of an RBD Solver |
| **LiquidSurfaceMesher** | closed mesh around the liquid (detail, anisotropy, smoothing) and the look of the water (color by depth, refractive index, roughness, foam) |
| **WhitewaterEmitter** | spray, foam and bubbles as particles |
| **OceanSpectrum** | sea of wind waves (JONSWAP, FFT on the GPU) to the horizon, alone or as border and drive of a LiquidSolver |
| **GranularSolver** | sand and snow (material point method): angle of repose, cohesion, compaction. Sources, forces and obstacles are those of the liquid |
| **Deformable** | cloth from a mesh, a rope between two points or a soft body from the inside of a mesh |
| **DeformerPin** | holds points in place, on moving geometry or on a rigid body; with a key on *Holds* it lets go |
| **XPBDDeformerSolver** | computes cloth, ropes and soft bodies; wind, self-collision, rigid bodies in both directions |
| **FieldExpression** | a number or vector for every place as a formula, for example `curl(pos * 1.5, time * 0.4)` |
| **PaintField** | the same, painted with a 3D brush in the 3D view |

Particles carry a group: what the emitter throws out has 0, children have their *Child Group ID*. Forces, collision, curves and advection act on all or on one group.

### Rigid bodies and fracture

```text
A title shatters:  Text 3D ──> RBD Object (Packed) ──> Voronoi Fracture ──> RBD Constraint (Glue) ──> RBD Force (Explosion) ──> RBD Solver ──> Sim Output (Rigid Bodies)
Dust from it:      RBD Solver ──> RBD Debris ──> ParticleVolumeSource ──> VolumeSolver ──> Sim Output (Volume)
```

- **Several objects** lie in a row: every RBD Object takes along the bodies before it at the input *Objects Before*. *Group ID* says what a fracture, a constraint or a force acts on.
- **Solid nodes and single letters** can be bodies, not only meshes from files.
- **On impact:** with *On Impact* a body stays whole until something hits it harder than *Impact Threshold*. The pieces take over velocity and rotation.
- **Preview:** the physics runs on a thread of its own, the interface never waits for it. Finished frames stay in memory, large ones in the RAM budget with paging out.
- **Bake** saves rigid bodies like particles and volumes.

What air, water, sand, cloth and ropes do to the bodies is under [Coupling](#coupling-who-moves-whom).

### Coupling: who moves whom

| | moves rigid bodies | is moved by them |
| --- | --- | --- |
| Smoke, fire, shockwave | wind and pressure, *Push on Rigid Bodies* | yes, they are an obstacle |
| Liquid | buoyancy and flow | yes, it is displaced |
| Sand, snow | carries and brakes, one step later | yes |
| Cloth, rope, soft body | pull and pressure in the same frame | yes |

- **The input *Rigid Bodies*** at each of these solvers takes the output of the RBD Solver. Nothing more is needed.
- **Wind from smoke** also moves cloth and ropes, but only in this direction.
- **Fields** hold for everything: the same FieldExpression can drive particles, smoke, liquid, sand, bodies and cloth, shape a source or decide the strength of glue and ropes. CPU and GPU compute them alike (deviation at most 1.5 · 10⁻⁴).
- **Painting:** choose PaintField and drag in the 3D view, on surfaces or freely in the room. A stroke is one undo step.

### Liquids

```text
LiquidSource ──> LiquidForce ──> LiquidCollision ──> LiquidSolver ──> LiquidSurfaceMesher ──> Sim Output (Liquid)
                                       RBD Solver ──────┘    └──> WhitewaterEmitter ──> Sim Output (Particles)
```

- **Computation:** particles carry place, velocity and its change from cell to cell (APIC). Forces, viscosity and surface tension act on a staggered grid; a pressure solver (conjugate gradients with multigrid, exact surface with ghost fluid) makes it incompressible. *FLIP Share* mixes back: 0.95 is lively, 0 calm.
- **Substeps:** the solver takes more by itself when the liquid is fast. *Least Sub-Steps* is the lower limit.
- **Narrow band:** particles lie densely only near the surface, the grid carries the inside. In the large measuring scene that is 84 % fewer particles. The grid itself (about 100 bytes per cell) stays, so the memory as a whole drops less.
- **Rigid bodies** displace the liquid and float or sink by their density (wood goes in to 0.608, computed 0.609). That holds inside the box of the LiquidSolver.
- **Ocean:** an OceanSpectrum at the LiquidSolver fills its box, drives its borders and goes on outside without a seam. Below the sea no ground is needed: the water swallows what shines in.
- **Fine water:** *Ripples* at the LiquidSurfaceMesher are waves and threads of foam finer than the mesh. *Scattering* is cloudy water that throws light back. Foam arises where a fast surface curves outwards over several voxels.
- **Picture:** in the rasterizer refraction in screen space, absorption after Beer-Lambert, Fresnel reflection and foam. In the path tracer real refraction through several surfaces, total reflection and caustics. The mesh carries velocities, so motion blur follows the flow.
- **Preview and reserve:** if the graphics card cannot hold the grid while you work, the viewer shows a coarser preview and says so. Bake and export never compute coarser on their own; they report what is missing.

### Cloth, ropes and soft bodies

```text
Flag:      Mesh 3D ──> Deformable (Cloth) ──> DeformerPin (Box) ──> XPBDDeformerSolver ──> Sim Output (Deformables)
Pendulum:  Deformable (Rope) ──> DeformerPin (Start) ──> DeformerPin (End, Rigid Body) ──> XPBDDeformerSolver ◄── RBD Solver
```

- The stiffness does not depend on *Substeps*. Stiff ropes, heavy bodies on light cloth and fast motions need more of them all the same.
- The mesh of the cloth is subdivided to *Detail*; what is drawn is the shape of the original mesh, in the path tracer too.
- A rope tears above *Tears at*, cloth does not tear.

### Many particles

- Particles lie in blocks of 262,144. If a system does not fit into the free video memory, the GPU computes block by block; the next ones wait in RAM, the rest lies on the scratch drive. How much it uses follows what is free all the time, there is no setting for it.
- **Drawing:** what is invisible drops out on the GPU, the rest is drawn indirectly, discs sorted by depth. Up to 16.7 million particles in the picture every one is drawn, even if it is smaller than a pixel. Only above that (or if a third of the free video memory is not enough for all that can be seen; dead and hidden ones do not count) it draws a random, fixed share and enlarges it so that coverage and brightness are right.

### Coupling particles and volumes

```text
Trail:          ParticleEmitter ──> ParticleSpawn (Continuous) ──> ParticleAge ──> Sim Output
Smoke trail:    ParticleEmitter ──> ParticleVolumeSource ──> VolumeSolver ──> Sim Output
Dust in smoke:  ParticleEmitter ──> VolumeAdvect ──> Sim Output      (input Volume: VolumeSolver or OpenVDB Import)
Obstacle:       VolumeSource ──> VolumeCollision (Geometry: Sim Input) ──> VolumeSolver
```

- **ParticleSpawn:** children arise exactly where it happens, also in the middle of a step: a trail has equal distances at every speed. *Velocity Inheritance* passes on a part of the velocity, *Speed* is added in a cone (*Cone Spread Angle*) around the direction of flight. Children can have children themselves.
- **ParticleAge:** curves over the share of life that is over for size, opacity, rotation, drag and temperature, plus a color ramp beyond 1 (HDR) or the color of a black body. A double-click sets a key, Del deletes it.
- **ParticleVolumeSource:** every particle gives off smoke, heat, fuel and velocity along its whole way, not only at the end of the step. No strings of pearls arise, and the amount depends neither on the speed nor on the substeps.
- **VolumeCollision:** geometry becomes a distance field with a velocity of its own. Nothing flows through its surface; *Friction* 1 holds the smoke fast there (no-slip). *Edge Vorticity* strengthens the swirl beside it.
- **Vorticity confinement** is stable at every setting: high values approach a limit.

### Light and depth

- Volumes cast shadows on all 3D objects: every light is weakened on its way through the smoke after Beer-Lambert, per color channel, for diffuse and gloss. *Shadow on Objects* at VolumeSolver and OpenVDB Import sets the strength, *Shadow Absorption* the color the smoke swallows.
- Particles and volumes are combined by depth in one pass. A spark in the smoke shines through as far as the smoke before it is thin, also between transparent surfaces. That stays exact even if clouds still stand far behind: Yosu remembers the smoke per pixel at 32 places, and they lie where smoke and fire are. Overlapping volumes are marched together.
- Deep output and picture come from the same computation.

### Preview and bake

Without a bake the viewer simulates a reduced preview (default: a quarter of the particles, half the number of voxels per edge). **Bake Final Simulation** in the panel of the node computes every frame at full resolution in the background and saves it. Viewer, Render 3D, deep and export then read exactly these frames, bit for bit.

A bake holds only for exactly what it came from: values, keys, wiring, geometry, exact frame rate (numerator and denominator), working resolution, clip speed with time warp, plus size and time of change of every file read (mesh, picture, OpenVDB sequence). The look (particle size, color, curves other than drag, opacity, thickness, fire) stays free to change.

| State (color and text at the node) | Meaning |
| --- | --- |
| **Baked / Ready** | the bake matches the graph |
| **Dirty / Stale** | something changed; the viewer shows the preview, never old frames |
| **Baking** | is being computed just now |
| **Frozen** | held with **Freeze Cache**: stays valid whatever changes and is never deleted |

- **Auto-Rebake on Change** (on by default) bakes a simulation that was baked once anew in the background after a change, always from the first frame. It waits until nothing has changed for 1.5 seconds. If a file changes while baking, the result is discarded. After **Cancel** it starts again only with the next change.
- **Export:** if a bake is missing, the export asks: bake first, export without a bake (the full simulation then runs along) or cancel. With *If Not Baked: Bake before export* it happens without asking.
- **Place:** in the folder from **Settings → Memory**, otherwise in the application data, each under `YosuVFX Simulations`. A new bake replaces the old one of the same node.

### Export: OpenVDB and Alembic

- **Export…** in the panel writes from a bake what other programs read:
  - **OpenVDB** (`name.0001.vdb`, one file per frame): of the volume `density`, `temperature`, `flames` (fog volume) and `vel` (staggered), sparse and with 16 bit; of the liquid `surface` (level set) and `vel`, beside a volume `surface_vel`.
  - **Alembic** (`name.abc`, one file for everything): the mesh of the liquid with normals, velocities (`.velocities` and attribute `v`) and `foam`, plus cloth, ropes and soft bodies.
- **OpenVDB Import** reads single files and numbered sequences, float and double, with the usual names (`density`/`smoke`, `temperature`/`heat`, `flames`/`fire`, `fuel`, `vel`/`velocity` or three single components). If a number is missing, the previous one holds. The volume is drawn like one of our own and can carry particles. Files read stay in memory (up to 2 GB, most recently used first), even if a scene needs many of them in every step.
- A grid larger than *Most Voxels* is averaged down. Damaged files are reported.

| RTX 5080 (`simulation_solver_tests`, `simulation_render_tests`, `volume_shadow_deep_tests`) | |
| --- | --- |
| 2 million particles with turbulence, gravity and floor | 1.0 ms per step |
| volume 128³ / 256³ / 384³ | 4.9 / 44 / 132 ms per step |
| upres 2× / 4× / 8× (`sparse_volume_upres_tests`) | 6.3 / 26.6 / 407 ms, 16 / 89 / 747 MB |
| upres to 1024³ (24,642 of 2,097,152 blocks occupied) | 59.9 ms per frame, 549 MB instead of 20,480 MB |
| drawing 2 million spheres / sorted discs, 1920 × 1080 | 4.3 / 4.7 ms |
| drawing smoke, 1920 × 1080 | 1.6 ms |
| lit wall without / with smoke shadow, 1920 × 1080 | 0.9 / 0.7 ms |
| 500,000 discs in lit smoke, 1920 × 1080 | 4.1 ms |
| liquid 160 × 80 × 80, 1.84 M particles / with narrow band 0.45 M (`liquid_solver_tests`) | 30 / 28 ms per frame, 220 / 162 MB |
| liquid 272 × 136 × 136, 8.51 M particles / with narrow band 1.31 M | 129 / 98 ms per frame, 1037 / 661 MB |
| surface from 0.55 / 1.58 M particles, 2 cells per voxel (`liquid_surface_tests`) | 6.7 / 18.9 ms, 0.36 / 1.01 M triangles |
| 100 million particles with a budget of 64 MB GPU and 1 GB RAM (`particle_tier3_stress_tests`) | 1.7 s per frame |
| cutting 5000 fragments (`rbd_physics_tests`, CPU) | 42 ms |
| one step with 5000 rigid bodies (CPU) | 26 ms, at most 52 ms |
| 1.18 million grains of sand (`xpbd_granular_ocean_tests`) | 286 ms per step |
| cloth with 131,585 points, 20 substeps | 12.7 ms per step |
| sea of 412,672 triangles | about 33 ms |
| 1 million particles without / with FieldExpression (`simulation_field_tests`) | 0.12 / 0.50 ms per step |
| fetching the forces on the bodies from the GPU (`multiscatter_twoway_coupling_tests`) | at most 0.14 ms of waiting |
| 5000 fragments from the graph to the picture / backwards from memory (`rbd_graph_tests`) | 22 / 2.9 ms |

Limits:

- A bake has a format of its own (only occupied 8³ blocks, zstd). OpenVDB serves exchange, not as a cache.
- Volumes and lights with smoke shadows have no fixed limit; how many pictures a graphics card binds per shader limits them (on the RTX 5080 far beyond sensible scenes).
- Soft discs of all containers are sorted by depth together.
- Liquid: one per container, and so for sand and deformable bodies. The rasterizer shows no total reflection, and deep pictures know only its foremost surface.
- During a violent impact the volume of the liquid can deviate by some percent for a while (measured up to about 5 %), at rest it is below 0.5 %.
- Particles and volumes couple in both directions: particles that a VolumeAdvect lets the solver carry along can feed the same solver through ParticleVolumeSource. Every step reads the volume from the end of the previous one.
- Memory: the `MemoryTierManager` manages finished states and large rigid body frames (video memory, RAM, SSD, with repeated access on errors). The running step of a grid, the sand and the cloth must fit into video memory; only particles, spray too, are paged out while computing.
- Volumes: at most six per container. VolumeForce acts only where smoke already is. The push of very fast shockwaves on bodies turns out too small.
- Cloth, ropes and soft bodies: heavy bodies stretch light, stiff cloth and slip through with few *Substeps* (3.6 kg on 0.2 kg/m² fell through with 40, not with 100). Sharp corners poke through a loose mesh. Obstacles thinner than *Detail* need a smaller one. Clamped rope ends give no torque back to a body.
- Sand: *ParticleForce* and *ParticleAge* behind the GranularSolver do not act. Material that is too stiff is computed softer.
- Ocean: only deep-water waves, none longer than *Longest Wave*. From above the waves are seen to repeat; *Variation* prevents that and lets gusts pass over the water. *Time Offset* lets a container that starts later go on with the waves of an earlier one. Foam has no memory, and light does not come through the waves from below.
- Fields: `density` is 0 for bodies and for particles without a cable at *Volume*, 1 in liquid and sand. What is painted does not change over time.
- Files are watched, for USD also all layers and textures they refer to. Whether something changed is decided by the content (xxHash64), not the time of change.
- Bakes of a project never saved before stay lying after saving.
- A jump far ahead without a bake computes all steps between, and the viewer waits for it (rigid bodies compute on a thread of their own, the interface goes on). Every twelve steps a state stays in memory; so going back takes at most twelve steps.
- Bakes of older versions cannot be read and are computed anew. Normal maps do not hold on fragments.
- Pictures in the simulation (depth, masks) have the state of the shown frame when jumping, the right one when baking.
- A damaged frame is reported and simulated anew.
