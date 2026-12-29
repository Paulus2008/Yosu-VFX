# Architecture

About 230,000 lines of C++ and GLSL in two layers. The interface (`src/frontend/App`) knows the backend (`src/backend`), never the other way round.

## Rules

- `App/MainWindow.*` puts the interface together. Panels do not know each other: they get values and report changes through callbacks.
- One folder, one task. A module of the backend is split by task (`Audio/Mix`, `Audio/Master`, `Audio/Playback`).
- Vulkan stays in `RenderCore` and in the modules that draw. OpenColorIO stays in `Color/ColorManagement`, ncnn in `Matting/MatteEngine`.
- `Time`, `Concurrency` and `Scene3D` are plain C++ without Vulkan.
- Effects are data: a catalog describes nodes and parameters, a chain lists the passes, the GPU runs them. Every kernel has a reference on the CPU for the tests.
- OpenUSD stays in the add-on `src/addons/usd`, a library that `Scene3D/Import/UsdAddon` loads when the first USD file is opened. The program works without it.
- Work that takes time runs in the background. Threads hand over through queues without locks.

## Modules of the backend

| Module | Task |
| --- | --- |
| `Animation`, `Time` | keys of a value; exact frame rates and times as fractions |
| `Audio` | decoding, streaming, mix, spatial sound, master stage, playback, recording, sound library |
| `Captions`, `Conform` | captions; EDL, AAF, FCPXML, OTIO |
| `Color` | color management, LUTs, scopes, legalizer |
| `Concurrency`, `Memory` | thread pool, queues; memory budget, moving data to RAM and drive |
| `ControlSurface`, `VideoOutput` | control panels; NDI |
| `Diagnostics`, `Profiling` | crash reports on this computer; measuring points |
| `Effects` | node catalog, effect chain, roto, warp, grading, templates, composition of layers |
| `Export`, `Proxy` | pipeline of decoding, rendering and encoding; proxies |
| `Footage`, `FrameAnalysis`, `Keying`, `Matting`, `Tracking` | analyses that read many frames |
| `ImageIO`, `ImageRendering`, `Deep`, `Geometry` | EXR and other pictures, CPU paths, deep samples, transforms |
| `OpenFx` | host for OpenFX plugins, in a thread of its own |
| `RenderCore` | the one Vulkan device, upload, effect passes, scene renderer, path tracer, solvers |
| `Scene3D`, `Simulation`, `Text` | descriptions of scenes, simulations and text, without the GPU |
| `Shaders` | GLSL, compiled at build time; color shaders are compiled when the program runs |
| `Viewer` | decoder thread, frame cache, display |

## The way of a frame

```text
file > decoder (hardware or software) > upload
     > input color space to working space (32 bit float)
     > per clip: effects > grade > fades
     > transition and layers of the timeline
     > viewer: display transform        export: target color space > encoder
```

Viewer and export use the same code from the working space on. The audio mixer is the master clock of playback: a picture that comes too late is dropped, so sound and picture stay together.

## Simulations

A simulation is a graph of its own inside a node. `Simulation` holds the description, `RenderCore` the solvers. A state follows from the one before it, so a jump in time computes from the nearest cached state on. Particles and volumes are kept in chunks that move between video memory, RAM and drive.

Particles count the discs of a tile before they are written, so a crowded picture is drawn in parts and never thinned out. For particles inside smoke or fire, each pixel stores how much light the volume lets through at 32 depths, set where the volume absorbs or glows, not at even distances.

## Color pipeline

Input to working space, then effects, grade and fades of each clip, then transitions and timeline effects, then display and view or the target space. The working space is float and is never clamped.

## Layout

No text is cut off, nothing overlaps, and the window still fits 1280 x 720 with fonts at 150 %.

1. No fixed pixel size for an element with text. `Theme/UiMetrics.h` gives sizes that follow the font.
2. No shortened labels. The names of clips on the timeline are the exception.
3. A panel whose content grows lies in a `Workspace/ScrollPanel`.
4. Panels do not style controls. `Theme/AppTheme` holds the only stylesheet.

`ui_layout_integrity_tests` checks this.

## Memory tiers

1. Video memory of the graphics card.
2. RAM, up to the budget in *Settings > Memory*.
3. Files on the drive, removed when the program ends.

`particle_tier3_stress_tests` runs a simulation through all three and compares the result.

## Add an effect

1. Describe it in `Effects/Catalog/Library/<Category>Effects.cpp`.
2. Write the kernel in `Shaders` and its reference in `Effects/Kernels`.
3. Add the pass in `Effects/Stack/EffectChain`.
4. Add a case to the suite of its category in `tests`.

## Files

- Projects are JSON (`.yosuvfx`). They hold the edit and the paths of the media, not the media.
- `config/shortcuts.json` holds the default keys. Changes of the user are saved in the settings folder of the user.
- Source files are listed by group in `cmake/FXSources.cmake`, tests in `tests/FXTests.cmake`.
- Names that begin with `FX_` are technical names of build options and macros.
