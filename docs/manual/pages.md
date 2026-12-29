## Start window and studio demo

Started without a file, the program shows a start window: **Play Studio Demo**, **Open Project...**, **Start Editing**. Space, Escape or the last button close it; the check box *Show this at the start* switches it off. The main window stands ready before that, the start window holds nothing up.

**Help → Play Studio Demo** opens the same demo at any time. It is no video but a project of ordinary nodes and clips that the GPU computes while it plays (24 s, 1080p, 24 fps):

1. *Studio Intro*: volumetric light with shadows, metal type, camera move, lens flare, sparks with ZDefocus.
2. *3D Map Zoom*, reached by a 3D camera move.
3. *Liquid Chrome Type* in time with the music.

With it come music, impacts and a sound that flies around the listener and over their head in 7.1.2. During the show the window shows only the picture. Any key or click ends it, after that the project is open for editing. You are asked about unsaved work first.

Code: `App/Welcome` (`StudioDemo` builds the project, `CinemaMode` clears the window and restores it, `WelcomeDialog`). `studio_demo_tests export <file.mp4>` writes the demo in UHD.

## Pages and panels

```text
┌──────────── Menu / toolbar ───────────────────────────────────┐
│ Left panel  │            Viewer (center)           │ Inspector │   side panels
├─────────────┴──────────────────────────────────────┴───────────┤
│ Lower area (WorkspaceArea): page Edit / Color / Effects / Audio │
├─────────────────────────────────────────────────────────────────┤
│ ▶ ■          [Edit] [Color] [Effects] [Audio]                   │   PageBar
└─────────────────────────────────────────────────────────────────┘
```

| Page | Content | Module |
|---|---|---|
| **Edit** | The timeline over the whole width and height of the area (grows with the window), with room behind the last clip, fades and transitions by drag and drop from the left panel, fade points and transition edges you can drag ([details](timeline.md#timeline-left-panel-and-transitions)), a ruler with frame numbers and a frame mark at the playhead. During playback the view turns pages with the playhead; at the end playhead and view return to the start | `App/Timeline/TimelineWidget`, `TimelineEffectRules` |
| **Color** | A header with clip choice, comparison, looks and scopes, below it the stages and the tools Primaries, Curves, Window, Qualifier and LUT (see [Color page](#color-page-stages-curves-windows-qualifier)). Always acts on exactly one clip (the topmost at the playhead or by clip choice) and edits its grade (`ColorGrade`), a stage of its own after the clip effects, no node in the graph (see [Effects per clip](effects.md#effects-per-clip-free-order-transitions)) | `App/Color/ColorPanel`, `App/Color/Controls`, `App/Color/Looks`, `App/Color/Scopes` |
| **Effects** | Library by category (without transitions) → **node graph per clip** (Media In → nodes → Media Out; drag a library entry into the graph = unconnected module, drag port to port = connect, click a cable + Del = delete the connection, drag a node = place it freely, drag on empty ground = selection frame (move marked nodes together), middle mouse button = pan, wheel = zoom, click = parameters, dot/double-click = bypass, Del = delete the node); drag an image or video from the media bin = media node; right-click a node = Merge over / behind the clip or swap background/foreground → parameters of the chosen node with keyframe diamonds, key jump and auto key; at the very bottom the **key timeline** of the clip with white ticks at the keys of the chosen node. Mask nodes show their handles in the viewer, the math node its function on a scale (roll-off at the falloff port of masks). Clip choice: topmost clip at the playhead (default) or a clip below it. Details: [Keyframes, masks in the viewer and media in the graph](effects.md#keyframes-masks-in-the-viewer-and-media-in-the-graph), [Background, merge tool and math falloff](effects.md#background-merge-tool-and-math-falloff), [Selection and navigation in the node graph](effects.md#selection-and-navigation-in-the-node-graph) | `App/Effects/EffectsPanel`, `EffectNodeGraph`, `ClipTargetSelector`, `EffectParameterEditor`, `KeyframeStrip`, `CurvePlot`, `App/Viewer/MaskOverlay` |
| **Audio** | Channel strips of all audio tracks (fader −∞…+12 dB, pan, mute, solo, level, LFE send, Stereo / Surround / Direct), master strip (channel layout, LFE filter, limiter, loudness, monitoring, export); beside it as tabs the surround room (2D / 3D), **EQ & Dynamics** and **Sounds**, each also as a window of its own, and the timeline with only the audio tracks (the same widget, cuts act on the project) | `App/Audio/AudioMixerPanel`, `SpeakerList`, `AudioLevelMeter`, `SpatialPanel`, `SpatialViewport`, `ProcessingPanel`, `EqCurveView`, `SoundBrowser`, `App/Workspace/PopoutTabs`, `TimelineWidget::setTrackFilter` |

Structure and interfaces (only data in, data out):

- `WorkspacePage` (enum with name, id, icon path), `PageBar` (buttons + transport; `setPageHandler`, `setTransportHandlers`, `setCurrentPage`), `WorkspaceArea` (one widget per page; `setPageWidget`, `showPage`). They are in `src/frontend/App/Workspace`; the icons in `Workspace/Icons/*.svg` (Qt resource `:/workspace/…`).
- The panels do not know MainWindow. Each reports changes through exactly one handler with the complete new state: `ColorPanel` → `ColorGrade`, `EffectsPanel` → `EffectStack`, `AudioMixerPanel` and `SpatialPanel` → `AudioMix`. The other way round MainWindow sets the state with `setGrade`, `setStack` and `setMix` (e.g. when a project is loaded). `ColorPanel` also reports the before/after comparison (`GradeCompare`) through a handler of its own, purely a viewer setting. `ScopesPanel` gets finished measurements (`VideoScopes`) and a still.
- **Clip target (strictly per clip):** effects always belong to exactly one video clip; there is no effect stack across the timeline any more. The Color and Effects pages have a clip choice (`ClipTargetSelector`): the default is "Top clip at playhead", the topmost visible clip under the playhead (`TimelineModel::topVideoClipAt`, the same rule as `layersAt`: Video 1 is on top). Below it lists all video clips at the playhead in stacking order from top to bottom (`TimelineModel::videoStackAt`); a chosen clip stays held even when the playhead leaves it, until "Top clip at playhead" is chosen or the clip is deleted. MainWindow (`setEffectTarget`, `refreshEffectPanels`, `applyScopedStack`, `applyScopedGrade`) writes changes only to this clip, by `TimelineWidget::setClipEffects` (Effects page) or `TimelineWidget::setClipGrade` (Color page). Without a clip at the playhead the panels are empty and locked. Older projects with effects across the timeline (`"processing"` → `"effects"`) are converted when loaded: the effects are appended to the graph of every video clip (`moveTimelineEffectsIntoClips`).
- **No rebuilding while dragging:** `EffectParameterEditor::setEffect` rebuilds the controls only for another effect; otherwise the existing ones take the values (signals blocked). `EffectsPanel::setStack` rebuilds the graph only when nodes or bypass change. Before that every change rebuilt both panels and broke off a slider being dragged.
- `EffectNodeGraph` (QGraphicsView) shows the graph of a clip: Media In and Media Out as fixed start and end, effect nodes placed freely (positions are saved in the project), cables as Bézier curves. Every node has one output and the inputs its effect declares (`EffectDefinition::inputPorts`): normal effects **Input** and an optional **Mask** input, **Merge** has **Background**, **Foreground** and **Mask**, the keyers also **Garbage**, **Holdout** and **Core**, mask generators have no picture input, **Invert Mask** a mask input. Mask ports, mask outputs and mask cables are **yellow throughout**, see [The yellow mask port](effects.md#the-yellow-mask-port). One output may feed any number of inputs, an input takes one connection (a new one replaces the old), loops are refused. Everything Media Out depends on through any port is computed. Nodes off that path (freshly dropped modules, dead branches) are drawn dashed and cost nothing. If Media Out or a required input on the way is open (e.g. the foreground of a merge), Media Out shows a **transparent picture**: neither the unprocessed clip nor an older result slips through (see [Media Out: deterministic](effects.md#media-out-deterministic)). The note below the graph names the reason and the node with the open input. An open mask input is ignored.
- **Auto snap / auto connect:** a cable need not be dragged exactly onto a port. Let go anywhere on the body of a node and it snaps into the fitting input (`EffectStack::bestPort`): a mask (the output of a mask node) into the mask input, a picture into the first free picture input (Input or Background, then Foreground), otherwise it replaces the main input. Inputs that would form a loop are skipped. If you drag from an input, the cable snaps to the output of the node under the cursor. While you drag, the target node (orange frame) and the target port (enlarged, orange) are highlighted, and the dashed cable already jumps to the port it will snap into.
- `EffectParameterEditor` builds the controls of the Effects page generically from the `EffectParameter` descriptions of the catalog (number → slider + spin box, choice → combo box, color → color field + R/G/B). New effects therefore need no UI code. The Color page no longer uses it but has controls of its own (`App/Color/Controls`, see below).
- MainWindow keeps the values of the timeline in `TimelineProcessing` (`App/Project`): the audio mix (the former effect stack of the timeline remains only for reading old projects). Clip effects, grade, fades and transitions lie at the clips (`TimelineClip::effects`, `grade`, `transition`, `transitionFrames`, `fadeInFrames`, `fadeOutFrames`). Mixer (`AudioMixer::setMix`) and export (`VideoExportRequest`) get them directly; the viewer gets a finished composition per frame (see below). The project saves the timeline values under `"processing"`, the clip values in every clip (`"effects"`, `"grade"`, `"transition"`, `"transitionFrames"`, `"fadeInFrames"`, `"fadeOutFrames"`; old projects with `"dissolveFrames"` are read as a cross dissolve). Very old projects with one grade for the timeline under `"processing"` (`"grade"`, `"gradeEnabled"`) are converted when loaded: the grade becomes a `color.correction` node in the graph of every video clip (not the clip grade of the Color page).

### Color page (stages, curves, windows, qualifier)

The grade of a clip consists of up to 24 **stages**. Each is a correction of its own with primaries, curves and a table, if you like only inside a window and only for certain colors.

```text
Picture of the clip ─► stage 1 ─► stage 2 ─┬─► stage 3 ─────────┬─► stage 5 ─► fades, transition
                                           └─► stage 4 parallel ┘
in every stage:  primaries ─► curves ─► table     mixed with  window × qualifier
```

- **Stages** (`App/Color/Stages/StageStrip`): add, name, move, copy, switch off, delete. **Parallel** gives a stage the same picture as the one before; what each changes is added.
- **Primaries:** exposure, contrast with pivot, saturation, soft clip with clip level, plus four color wheels: lift, gamma, gain and offset. Soft clip bends highlights from `Level · (1 − Soft Clip)` smoothly towards the level, without a kink and without exceeding it.
- **Curves:** luma, R, G, B and hue vs hue, hue vs sat, hue vs lum, lum vs sat and sat vs sat. A monotone cubic curve lies between the points, it never overshoots. In a linear working space curves and qualifier compute in ACEScct.
- **Window:** circle, rectangle, Bézier path or gradient, with a soft edge, inversion, keyframes and handles in the viewer. If you like, a window follows a tracker from the graph of the clip.
- **Qualifier:** selects colors by hue, saturation and luma, picked and widened with the eyedropper in the viewer. Denoise, clean black / white and blur tidy the key; it can be shown as a gray picture.
- **LUT:** `.cube` files (3D up to 129 points per axis, 1D up to 4096), with amount and a choice of encoding. The numbers are in the project, the file is no longer needed. **Export** writes the whole grade as a table of 33 points, without the windows: a table knows no place.
- **Keyframes:** the row **◀ ◆ ▶** at the lower edge sets keys for the open tool: primaries, curves, qualifier and window. A tool with keys gets a key at the playhead with every change. Between two keys the value runs Smooth, Ease, Linear or Hold (`backend/Effects/Grading/GradeKeys`).
- **Shot match:** matches a clip to a reference still. The result is an ordinary stage with three curves and saturation that you go on changing by hand.
- **Before / after:** **Graded**, **Original** or **Split** with a border you can move. It holds only in the viewer and only on this page (`GradeCompare`), project and export never see it.
- **Looks:** copy, paste, save and delete in the **Look** menu. Saved looks belong to the user (`grade-looks.json`) and contain all stages, but no trackers.
- **Handling:** number fields can be dragged, **Shift** is ten times finer, a double-click resets a value. Small values are shown with as many decimals as they need (0.0125 m instead of 0.01 m); up to six can be typed. Every change is reported exactly once and is one undo step.

Data flow: the only source is `TimelineClip::grade` (`ColorGrade`). The panel shows it and always reports the whole new value. `ColorGrade::chain()` turns it into passes of an `EffectChain` (kernels 81 to 84), the same in viewer, export and CPU reference; a neutral stage costs no pass. Measured (RTX 5080, 4K, with upload and readback): one stage 25.2 ms, all tools together 3.8 ms more. Projects with the former single-stage grade open unchanged.

#### Scopes and reference stills

- The **Scopes** dock shows a **waveform**, **RGB parade**, **histogram**, **vectorscope** or the **CIE 1931 diagram** (with the triangles of Rec.709, P3 and Rec.2020).
- **Scale:** code (0–100 % / IRE), PQ (0–10,000 nits), HLG (0–1000 nits) or ACEScct. Values beyond the scale count at its edge and as clipped.
- **Signal:** what the numbers mean is derived from the output you set (`VideoSignal`); it can also be fixed by hand. Light 1.0 is 100 nits.
- **Measured on the GPU** (`scopes.comp`, `VulkanScopeMeter`): on the 32-bit float picture of the viewer after output transform and legalizer, at full resolution, without bars. All scopes together need 2.24 ms of GPU time at 4K; the GUI does not wait for them (longest call 0.28 ms). Without Vulkan the CPU computes the same.
- **Grab Still** holds the picture of the viewer; still and live picture then stand below each other on the same scale. Stills hold for the running session.

#### Legalizer

**Settings → Timeline** or the Scopes dock: Rec.709 or Rec.2020 at 100 IRE, Rec.709 gamut or Rec.2020 at 1000 nits. It is the last step before quantization, the same in viewer, scopes and export. Colors outside the gamut lose only as much saturation as needed, highlights roll off below the limit and keep their hue; what is allowed stays unchanged apart from a soft knee.

### HDR display, video output and control surfaces

- **HDR in the viewer:** if the screen is set to HDR, **View → HDR on HDR Screens** shows PQ and HLG at their luminance (10 bit, HDR10 PQ, otherwise HLG). What is brighter than the screen rolls off softly. Nothing changes on SDR screens. The code is in `backend/Color/Signal/SignalMapping` and `RenderCore/Display/ScreenLight`.
- **Video output:** **View → Video Output…** sends the picture of the viewer with timecode and sound (2 or 8 channels) into the network through NDI. It is looked for only at run time: the *NDI Runtime* must be installed. What goes out is what the viewer shows, including its resolution and proxies. A thread of its own keeps the beat (`FramePacer`), the GPU packs the picture (UHD 0.57 ms).
- **Control surfaces:** **View → Control Surfaces…** connects Mackie Control (MIDI) and Tangent panels (through the Tangent Hub). Trackballs, rings and knobs move the chosen stage of the Color page as long as it is visible; faders and keys control tracks and transport. Motor faders and displays follow the program.
- **Test bench:** protocols, timing and data paths are tested with imitated devices (NDI loop at 59.94 fps: 89 of 90 pictures, none late). The NDI Runtime, an HDR screen and real panels were not available.

### Cryptomatte

The **Cryptomatte** node (Keying) makes a matte from the id layers of an EXR. In the viewer **Pick Object** takes an object by a click, `Shift`+click adds more or removes them; in the panel below it also works by name. The matte keeps half-covered edges. Object, material and asset are read after the Cryptomatte specification, names from the manifest, also from a file beside it. UHD costs 68 ms per matte including reading the file.

### OpenFX plugins

At the start the program looks in the usual OFX folders and in `OFX_PLUGIN_PATH`. Image effects found there appear as the category **OpenFX** in the node library; **View → OpenFX Plugins…** shows all of them with the reason if one does not run. They are read in a process of its own: if a plugin crashes there already, the program stands.

Limits: computing runs on the CPU, the viewer shows the previous picture until the new one is ready, the export waits. Plugins that read other frames (denoise, retime) get them: before every picture the program asks which ones they need and hands over at most 32, the nearest first. Before the first frame of the source stands the first one. The host has not been tested with commercial plugin packages. There are no handles of plugins in the viewer, no buttons and no custom parameter types. If a plugin crashes while computing, it takes the program with it. UHD there and back costs 17.8 ms without the plugin.

### Python scripts

**Scripts → Script Console** opens the console; scripts from the user folder and from a folder `Scripts` beside the project are in the same menu.

```python
import yosu
timeline = yosu.project().timeline
for clip in timeline.clips:
    if clip.track.startswith("V"):
        clip.graph.add("blur.gaussian")
yosu.render("C:/out/review.mov", codec="h264").wait()
```

- Python runs as a process of its own and talks to the program through messages; a call costs 0.03 ms, the interface stays usable. **Stop** ends a script at once, the variables of the console are lost. Every change is an undo step; `apply([...])` puts many changes into one.
- Python 3.8 or newer must be installed, it does not come with the program.
- Scripts have the same rights as the user. Only start what you know.
- While a dialog is open or something is dragged, changes are refused. So is an export with simulations that are not baked. Clips are inserted overwriting.

### Path tracing in Render 3D

**Renderer → Path Tracing** at the Render 3D node follows paths of light instead of rasterizing: soft light from surfaces, light scattered many times, glass, metal and shadows arise without extra settings. The light type **Area** and **Transmission** and **IOR** of the material belong to it.

- **Controls:** *Samples per Pixel* (128), *Bounces* (6), *Denoise*, *Clamp Indirect* (10; limits very bright single paths, 0 = exact).
- **Viewer:** the picture appears after the first sample and gets finer. It is computed on a thread of its own in slices of 6 ms, a start occupies the calling thread for at most 0.006 ms. The export waits for the finished picture.
- **Card:** with hardware ray tracing (`VK_KHR_ray_query`), otherwise with a tree of our own in the compute shader. Both give the same picture.
- **Measured** (RTX 5080, 1920 × 1080, one million triangles, 16 samples, 4 bounces): 53 ms with ray queries, 595 ms without (up to a third more, depending on the state of the computer). At 8 samples the denoiser lowers the error to less than half.
- **Data:** finished pictures are in blocks of the `MemoryTierManager`, acceleration structures have a budget of 1 GiB.
- **Steps:** a picture is computed in short steps (6 ms beside the viewer, 50 ms in the export), from several whole pictures down to 64 × 8 pixels. How expensive a strip is, the renderer remembers from the sample before. If the graphics card refuses a step, it is repeated smaller. Every pixel depends only on itself and the number of the sample, so the picture is bit-identical for every division (`pathtracing_render_tests`, with smoke, fire and particles `multiscatter_twoway_coupling_tests`). Simulations are finished and their state copied before the first path starts.
- **Particles and volumes:** particles are spheres, discs or glow in the same tree as the meshes, smoke and fire scatter light many times and light their surroundings. Scenes of meshes only use a leaner pipeline of their own.
- **Millions of fine particles:** *Particles* off leaves them out of the path tracer. A second Render 3D with the same scene and *Holdout* (rasterizer) draws only the particles: bodies, smoke and water hide them there but are not visible themselves. Laid on top with a merge this gives the same picture as rasterized together. Soft particles have the color you give them; lamps do not light them.
- **Limits:** thin smoke in the light of a lamp appears about a quarter as bright as rasterized. The smoke color tints the first scattering, *Scattering* the others; *Sky Shadow* holds only when rasterizing. Deep data and the other layers (depth, normals …) always come from the rasterizer. No depth of field of the camera in the path tracer (use ZDefocus), grid and axes do not appear in it, and the order of coincident transparent surfaces is not defined.
