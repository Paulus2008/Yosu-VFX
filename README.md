# Yosu VFX

Yosu VFX is a free desktop program for film work: editing, node compositing, 3D, simulation, color and surround sound in one window, computed on the GPU with Vulkan. It is written in C++17 with Qt Widgets.

**Version 1.1, an early phase.** Save often and keep copies of your projects. There is no warranty, see [LICENSE](LICENSE).

## What it does

| Area | In short |
| --- | --- |
| **Edit** | Any number of video and audio tracks, trim tools, J-K-L, source monitor, multicam, several timelines, titles, transitions, captions, proxies, autosave. Exchange by EDL, AAF, FCPXML and OTIO |
| **Effects** | A node graph for every clip: merge, keying, roto and paint, warp, optical flow, ZDefocus, glow, lens flare, pixel math, expressions, Cryptomatte, deep compositing, EXR with all layers. OpenFX plugins of other makers |
| **3D** | OBJ, USD through a free add-on, PBR materials, extruded text, projections, a rasterizer and a path tracer with volumes, glass, motion blur and a denoiser |
| **Simulation** | Particles (tested with 100 million), smoke and fire on a sparse grid, liquids with foam, ocean, sand and snow, cloth, ropes, soft bodies, rigid bodies and fracture, coupled with each other. What does not fit on the graphics card moves to RAM, then to the drive |
| **Tracking** | 2D, planar, camera and object tracker |
| **Color** | OpenColorIO and ACES, wheels, curves, windows, qualifiers, shot match, HDR scopes, legalizer |
| **Audio** | Stereo to 9.1, moving sources, Ambisonics, binaural monitoring, EQ, dynamics, true-peak limiter, loudness, recording, ASIO, 164 sounds and 15 pieces of music that come with the program |
| **Output** | H.264, HEVC, AV1 (also lossless), ProRes, DNxHR, FFV1, EXR, ADM BWF. NDI if it is installed |
| **Automation** | Python scripts that control the open project |

The full list is under [Everything it does](#everything-it-does), every detail in the [manual](#manual). The user guide is [docs/UserGuide.html](docs/UserGuide.html), in the program under *Help > User Guide*.

## Requirements

- Windows 10 or 11, 64 bit
- A graphics card with a current driver for Vulkan 1.3. Simulations and path tracing in high quality want 8 GB of video memory or more
- 16 GB of RAM, better 32 GB

The code for macOS (Metal through MoltenVK) is in the repository, but it has not been built or tested on a Mac yet.

## Install and remove

There is no ready setup yet: for now, [build it yourself](#build-it-yourself) with one command. Once there is a setup, it is on the page of the [releases](../../releases). It installs into a folder of your choice. A shortcut on the desktop, an entry in the start menu and the link to `.yosuvfx` files are options you can switch off.

The setup will not be signed at first, so Windows SmartScreen shows a warning.

**USD files:** OpenUSD is not part of the setup. Whoever wants to open `.usd`, `.usda`, `.usdc` or `.usdz` files downloads `YosuVFX-USD-Addon` of the same version from the releases and unpacks it into the program folder. The program finds it at the next start.

To remove the program, use *Windows Settings > Apps > Installed apps > Yosu VFX > Uninstall*, or start the maintenance tool in the program folder. Your projects stay where they are.

## Everything it does

- Import images (**File → Import Media**, Explorer dialog) and show them in the viewer, among them **EXR** as unlimited RGBA32F (HDR). Imported media first stay in the project bin. 3D files (OBJ, USD, FBX) are chosen by the Mesh 3D node through the same dialog; USD needs the free USD add-on.
- **Pages at the bottom (Edit / Color / Effects / Audio):** the lower area across the whole width of the window shows, depending on the page, the timeline (**Edit**), the grade of the selected clip (**Color**: stages with color wheels, curves, windows, qualifier and LUT, shot match, before/after, looks, plus the Scopes dock), the node editor of the effects (**Effects**) or the audio mixer beside the audio tracks of the timeline (**Audio**). You choose in the bar at the very bottom; it has vector icons (SVG) and a small transport (play/pause, stop), so playback also runs without the timeline page. Shortcuts: `Ctrl+T` Edit, `Ctrl+Shift+C` Color, `Ctrl+E` Effects, `Ctrl+M` Audio, `Ctrl+D` cross dissolve at the nearest cut. Viewer and side panels stay on every page. The area can be docked at the bottom, placed freely and maximized through its title; the title shows the active page.
- Any number of video and audio tracks (a new project starts with four and four) with drag and drop, moving clips, trimming, cutting, stepping by frame, deleting with Backspace without ripple, zoom and in/out marks. Audio clips show their waveform; its detail follows the zoom. Linked video and audio segments keep their link ids across cuts and reloading; with linked editing on, matching segments move together and atomically. Synchronization can be switched off for a while without losing the link.
- The selection and the razor tool exclude each other; the active tool is highlighted. The razor is switched off when you change to the selection tool.
- Video preview drawn by Vulkan on **one** shared device for all viewports. Our own FFmpeg path decodes all formats, in hardware where possible (NVDEC, D3D11VA, VideoToolbox, VA-API), otherwise in software. The pictures land in memory the GPU can read (zero-copy); an upload worker converts them away from the GUI thread. See [Decoding](docs/manual/playback.md#decoding).
- **Playback resolution and proxies:** under high load the viewer decodes and computes at half or quarter resolution, by itself (**Auto**) or when you ask for it, and videos get intra-only proxies of half the size in the background. The export always reads the originals at full resolution. See [Proxies and playback resolution](docs/manual/playback.md#proxies-and-playback-resolution).
- **Editing as in an NLE:** J-K-L shuttle with pitch-true sound, audio scrubbing, undo / redo for every edit, snapping, source monitor with sound and insert / overwrite / replace, trim tools with a split preview, SMPTE timecode through the number pad, and markers. See [Editing and navigation](docs/manual/timeline.md#editing-and-navigation).
- Audio is the master clock: our own mixer (`AudioMixer`) mixes all audio clips of the timeline into one output stream. The number of samples the device has played drives the playhead, and the presentation compares the `ptsUs` of every decoded frame with this clock. Frames that come too late are dropped instead of letting the picture fall behind the sound. Sound is streamed from the files (a ring buffer per clip, filled by a decode worker) and no longer decoded into memory completely in advance.
- Video export with a choice of codec, container, resolution, orientation and bit depth: H.264 (High Profile, 8 bit), **HEVC and AV1 with 10 bit** (all three through FFmpeg with hardware encoders NVENC / AMF / Quick Sync; H.264 falls back to OpenH264, AV1 also runs in software through SVT-AV1, on request lossless), Apple ProRes (422 Proxy to 4444 XQ), Avid DNxHR (LB to 444) and lossless FFV1 with 8/10/12/16 bit (FFmpeg). Codecs with a fixed profile lock the bit depth, see [Export](docs/manual/playback.md#export). Orientation **landscape / portrait / square** by a click, **fixed resolution presets** as in the timeline settings. **Alpha channel** with ProRes 4444 and FFV1 (locked for all other codecs). The export computes the complete color pipeline on the **GPU** (OpenColorIO's own shader, exact), at every bit depth, with alpha and **GPU effects in the working space**; a UHD frame takes about 11 ms instead of 2.3 s on the CPU.
- Color management through OpenColorIO for stills **and** GPU video playback in a fixed order: **input → working space → per clip: effects → grade → fades → blend and timeline effects → display/view** (viewer) or **→ target color space** (export). The grade of the Color page belongs to the single clip; there is no master grade across the timeline. The working space is float and never clamped to [0, 1]; highlights, HDR values and super whites survive. In the viewer both stages run as 3D LUTs behind a shaper curve (log2 for scene-linear spaces), in the export as OCIO GPU shaders, see [Color management](docs/manual/playback.md#color-management-opencolorio).
- **Exact time base:** the timeline has an adjustable frame rate (23.976 / 24 / 25 / 29.97 / 30 / 48 / 50 / 59.94 / 60 fps) as an exact fraction (`FrameRate {num, den}`, e.g. 24000/1001). Every clip carries the time base and length of its source. A point on the timeline maps exactly to the source time, without rounding to milliseconds; if the source rate differs, a rule you choose decides: hold the frame, nearest frame or frame blending (see [Time model](docs/manual/playback.md#time-model)).
- **Chroma and alpha all the way:** ProRes 4444 stays 4:4:4 with 12 bit and alpha, from decoding through the GPU upload to the export. With **View → Channels** the viewer shows RGB, alpha, R, G or B, transparency over a checkerboard. In the RGB view the picture lies over **black**, see [Display](docs/manual/playback.md#display).
- Audio is cut in the timeline. The **Audio** page shows the same timeline, filtered to the audio tracks, beside the mixer and the surround room; there is no separate audio edit any more.
- **Surround up to 7.1.2 / 9.1:** the project mixes in stereo, 5.1, 7.1, 7.1.2, 9.0 or 9.1. Every audio track is **Stereo** (pan), **Surround (3D)** (a source in the room with position and radius, both with keyframes) or **Direct** (without panner to speakers of your choice). On a surround track a multichannel file (up to 16 channels) plays as a **bed**: each channel on its speaker, LFE included. **Ambisonics** (AmbiX, 1st to 3rd order) is decoded to the layout and can be rotated with keyframes. Added to that: an LFE send per track, a true-peak limiter and loudness metering (LUFS) on the master. You listen discretely (up to 10 channels straight to an audio interface, also through ASIO, with free assignment of the outputs), as a stereo downmix or binaurally on headphones through a calculated head or your own measured one (SOFA) (see [Audio mix and surround](docs/manual/audio.md#audio-mix-and-surround)).
- **Recording and sound processing:** the **R** switch in the track header records a microphone or interface (also ASIO) straight onto the timeline. Every track has a gate, compressor, 6-band EQ with live spectrum, a sub generator and a send into the room of the project; 164 sounds and 15 pieces of music come with the program, and an export hits a LUFS target exactly (see [Recording](docs/manual/audio.md#recording), [Channel strip: EQ, dynamics, sub and room](docs/manual/audio.md#channel-strip-eq-dynamics-sub-and-room)).
- **Audio export:** File → Export → Export Audio... writes the sound only, as WAV, ADM BWF (bed and objects as object-based mixing tools read them), AIFF, FLAC, AAC or Opus, on request with one file per track (stems). The video export takes the mix in stereo or with all channels of the project.
- **Ready for broadcast:** HDR scopes and legalizer, SMPTE timecode with drop frame right into the file, a caption track with import and export, and a check before every export. See [Scopes](docs/manual/pages.md#scopes-and-reference-stills), [Captions](docs/manual/timeline.md#captions), [Timecode](docs/manual/timeline.md#timecode) and [Check before the export](docs/manual/playback.md#check-before-the-export).
- **One look:** `App/Theme/AppTheme` sets the Fusion style, a dark palette and one stylesheet for all controls (buttons, tool buttons, tabs, combo boxes with their lists, spin boxes, input fields, check boxes, sliders, tables, scroll bars). The lists have light text on dark ground and a blue selection. Panels do not style controls themselves; `main.cpp` and the UI tests call `AppTheme::apply`.
- **Everything readable:** no text is cut off, nothing overlaps, and the window can be made as small as 1280 × 720 even with 150 % font size. What does not fit scrolls (`App/Workspace/ScrollPanel`); all sizes follow the font (`App/Theme/UiMetrics.h`). `ui_layout_integrity_tests` checks these rules.
- Only the **left panel** (media bin and effects panel with fades and transitions) and the **Inspector** (right) remain at the sides. Effects and the music editor are no side panels any more. Title bars and tabs of the side panels have their own colors (MainWindow stylesheet): title `#252a32` with a blue lower edge `#3d7fc4`, tabs `#2a2f37`, active tab `#2f4b69` with the accent `#5aa9e6`.
- **3D path:** mesh, camera, light, transform and merge nodes build a scene in the effects graph (OBJ built in, USD through its add-on, FBX optional). Material: Cook-Torrance (GGX) with textures, alpha cutout and blend; lights: directional, point, spot and environment, with soft shadows. **Convert to 3D** puts 2D pictures into the room as cards, with depth per pixel, a depth map and camera projection (also onto meshes). **Render 3D** renders the scene on the GPU as a picture in the working space into the 2D chain, on request with `depth`, `normal`, `position`, `velocity` and deep samples in 32-bit float. **Mesh Manager**, **Light Manager** and **Camera Manager** dock below Render 3D if you want them (camera changes by frame ranges, camera profiles as presets); none is required, Render 3D + Mesh 3D + Media In give a picture at once. The library sorts 3D into **Mesh**, **Light**, **Camera** and **General**. At the top of the viewport a **2D/3D switch** changes to the simplified 3D view (orbit, grid, axes) or the final render as soon as a scene reaches Media Out. See [3D path](docs/manual/3d.md#3d-path-scene3d).
- **Start window and studio demo:** see [Start window and studio demo](docs/manual/pages.md#start-window-and-studio-demo).
- **VFX containers:** put nodes of a graph into a **VFX Subnet** with `Ctrl+G`; it can be baked as a whole. See [VFX containers](docs/manual/effects.md#vfx-containers-vfx-subnet).
- **Media Out is deterministic:** an open graph shows transparent instead of the unprocessed clip, media nodes never show a picture of another time. See [Media Out: deterministic](docs/manual/effects.md#media-out-deterministic).
- **Composition tool** (Edit page → Effects → Composition): a free compositing window of any size with a node graph up to Media Out and a key timeline. Dragged onto a video track it becomes a composition clip with a graph of its own. See [Composition tool](docs/manual/effects.md#composition-tool).
- **EXR sequences and AOVs:** numbered pictures as one clip, layers read only when needed, Shuffle and Channel Copy, export as float EXR with all layers. See [EXR sequences and AOVs](docs/manual/effects.md#exr-sequences-and-aovs). [Deep compositing](docs/manual/3d.md#deep-compositing) with any number of samples per pixel, reading and writing deep EXR. Also [Lens Distort, Grid Warp and Corner Pin 2D](docs/manual/effects.md#lens-distort-grid-warp-and-corner-pin-2d).
- **Simulations:** particles without a fixed limit (tested with 100 million: what does not fit on the graphics card moves through RAM to the SSD), smoke and fire on a sparse grid (up to 1024 voxels per edge), liquids with spray and foam, ocean, sand and snow, cloth, ropes and soft bodies on the GPU, plus rigid bodies, in a container and graph of their own. All systems act on each other; forces can be written as an expression or painted in space. A reduced preview while you work, **Bake Final Simulation** for full resolution; outdated bakes renew themselves. Smoke casts shadows on 3D objects, OpenVDB is read and written. See [Simulations](docs/manual/simulations.md#simulations).
- **Tracking:** **Planar Tracker** for flat surfaces, see [Planar Tracker](docs/manual/tracking.md#planar-tracker). **Camera Tracker (2D)**: motion of the picture (flow + RANSAC/Huber) in the background, the result as keys or through the motion port to Transform/Merge, see [Tracking](docs/manual/tracking.md#tracking-camera-tracker-2d). **Camera Tracker (3D)**: solves the real camera (features, bundle adjustment, distortion, alignment to the world) and drives a Camera 3D through its track input, see [Camera Tracker (3D)](docs/manual/tracking.md#camera-tracker-3d).
- **Compositing for shots:** **ZDefocus** (depth of field from a depth layer, focus by a click in the viewer), **Roto** (animated shapes with feather per point, ripple edit, binding to a tracker) and **RotoPaint** (non-destructive strokes, clone and reveal across place and time). See [ZDefocus](docs/manual/effects.md#zdefocus) and [Roto and RotoPaint](docs/manual/effects.md#roto-and-rotopaint).
- **Edit → Settings** (`Ctrl+Alt+S`) has these pages:
  - **Timeline:** resolution as a fixed preset (HD 720p to DCI 4K, portrait, square; no free width/height), frame rate and the rule for differing source rates, working bit depth (8/10/12 bit integer, 16 bit half, 32 bit float) and color management through OpenColorIO (input space of the media, working space, display, view). The values are saved in the project; those confirmed last are the default for new projects. The timeline shows the current format at the right of its control bar.
  - **Keyboard Shortcuts:** the keys of all actions; changes are saved per user.
  - **3D:** import convention (up axis, handedness, unit), default camera, viewer aids (grid, axes), default precision; details under [3D settings](docs/manual/3d.md#3d-settings).
- The main viewer can be moved to a window of its own on another monitor through **Window → Viewport**. Any number of further viewports can be opened as docks; each offers the view mode **Follow Current Frame** or **Hold Current Frame**. Tool preview can be chosen as soon as a tool delivers rendered preview frames.
- The workspace layout is saved through **Window → Viewport** or `Ctrl+Shift+W` and restored at the next start.
- Dropdown menus have contrast colors of their own in the stylesheet (`main.cpp`): white text on `#3a3d42` in the field and on `#26282c` in the open list, the selection white on `#2a6bb0`, disabled entries clearly set apart.

Effects run **entirely on the GPU as compute shaders**, in the viewer as in the export, and are sorted by category (Color, Blur & Sharpen, Stylize, Overlay, Composite, Deep, Transform & Tracking, Mask, Keying, 3D, Simulation, Transition). The library of the Effects page shows all of them except Transition, among them **Composite** (Merge with 19 modes, Pixel Math, Premultiply / Unpremultiply), **Mask** (rectangle, ellipse, Bézier and spline mask, Transform Mask, Matte Choker, Invert Mask) and **Keying** (Image-Based Keyer with clean plate, Luma and Chroma Keyer, Matte Refine, Color Unmix, Despill, Additive Keyer, Edge Extend, AI Core Matte with a model of your own). **Tab** in the graph searches for nodes and connects them. Numbers can be linked through **ƒ** with expressions and math nodes and animated in the **curve editor**; **DAG caching** computes shared branches of the graph only once per frame. Effects are **strictly per clip** (a node graph per clip, free order; Color Correction is still there as a node). The grade of the Color page is separate: a stage of its own per clip after its effects and before fades and blend, no master grade across the timeline. You drag fades and 17 transitions (from Cross Dissolve over Iris, Whip Pan and Lens Blur to Morph Cut) from the effects panel onto the edges of clips, with a check before the drop, settings in the Inspector and a preview in the right format. The viewer computes the effects exactly for the frame shown. Passes and blur radius have no fixed upper limit any more. Details: [Effects](docs/manual/effects.md#effects-gpu-compute), [Keying and node search](docs/manual/effects.md#node-search-keying-and-premultiplication), [Pages and panels](docs/manual/pages.md#pages-and-panels), [Timeline, left panel and transitions](docs/manual/timeline.md#timeline-left-panel-and-transitions), [Audio mix and surround](docs/manual/audio.md#audio-mix-and-surround).

## Manual

The chapters below describe everything in detail, how to use it and how it works inside.

| Chapter | What is in it |
| --- | --- |
| [Start window, pages and panels](docs/manual/pages.md) | start window and studio demo, the pages Edit, Color, Effects and Audio, Inspector, scopes, HDR, Cryptomatte, OpenFX, Python, path tracing |
| [Timeline](docs/manual/timeline.md) | tracks, editing and navigation, trim tools, multicam, exchange, titles, templates, transitions |
| [Effects](docs/manual/effects.md) | node graph, masks, keying, roto, warp, glow, keyframes, limits |
| [3D](docs/manual/3d.md) | scenes, cameras, materials, light, Text 3D, cards and projections, layers, deep compositing, 3D view |
| [Simulations](docs/manual/simulations.md) | particles, smoke, fire, liquids, sand, cloth, rigid bodies, coupling, bake, OpenVDB and Alembic |
| [Tracking](docs/manual/tracking.md) | 2D, planar, camera and object tracker |
| [Audio](docs/manual/audio.md) | mixer, surround, recording, channel strip, loudness, audio export |
| [Playback, color and export](docs/manual/playback.md) | decoder, memory, crash of the driver, clock, time model, OpenColorIO, codecs, logging, known limits |
| [Building and testing in detail](docs/manual/testing.md) | why the build is set up the way it is, what every test suite checks |
| [Configuration, structure, libraries](docs/manual/reference.md) | settings in the project file, folders of the source code, libraries |

## Build it yourself

On Windows, in a console:

```powershell
winget install Kitware.CMake Git.Git        # once; then open a new console
git clone https://github.com/Paulus2008/Yosu-VFX.git C:\dev\YosuVFX
cd C:\dev\YosuVFX
cmake -P build.cmake                        # downloads what is missing and builds everything
.\build-qt\YosuVFX.exe
```

The first build makes all libraries: about 40 minutes on a fast computer and 16 GB on the drive. [BUILD.md](BUILD.md) covers the build, the tests and the installer. [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md) explains how the code is organized, [CONTRIBUTING.md](CONTRIBUTING.md) how to take part.

## Privacy

This program will not transfer any information to other networked systems unless specifically requested by the user or the person installing or operating it.

There is no telemetry, no account and no automatic update. Crash reports stay on your computer. One function sends data over the network, and only after you switch it on: the NDI video output. Tangent control surfaces are reached through their hub on the same computer.

## Licenses

Yosu VFX is under the [MIT license](LICENSE). What you make with it is yours.

It uses libraries of others under their own licenses, among them Qt (LGPL 3) and FFmpeg (LGPL 2.1, built without GPL and non-free parts), both as replaceable DLLs. [licenses/components.json](licenses/components.json) lists every one, the texts are beside it, and the program shows them under *Help > About & Licenses*.

OpenUSD is not among them: it comes with the USD add-on only, under its own license.

The sounds and the music were made for this program by its own synthesis (`src/backend/Audio/Library`). They contain no recordings or samples of others and are under the MIT license too.

Encoding or decoding H.264 and HEVC can need patent licenses for commercial distribution. Obtaining them is up to you.

Product names belong to their owners. ASIO is a trademark and software of Steinberg Media Technologies GmbH.
