## Configuration

`config/shortcuts.json` delivers the default keys of the action ids. Your own changes from **Edit → Settings → Keyboard Shortcuts** are saved in the AppConfig folder of Qt and taken over at once; an empty shortcut disables the action. Double assignments are refused when saving. If an action is missing in the user file (a new action after an update), its default holds, unless the key already belongs to another action: then it stays unassigned instead of overwriting the user's assignment.

The timeline settings (**Edit → Settings → Timeline**) belong to the project and stand in the `.yosuvfx` file under `timeline`:

```json
"timeline": {
  "width": 3840, "height": 2160, "bitDepth": "half16",
  "inputColorSpace": "sRGB - Texture", "workingColorSpace": "ACEScg",
  "display": "sRGB - Display", "view": "Un-tone-mapped",
  "frameRate": "24000/1001", "frameRateConversion": "hold"
}
```

- `bitDepth` is one of `uint8`, `uint10`, `uint12`, `half16`, `float32`. `frameRate` is a fraction (`"25/1"`, `"30000/1001"`), `frameRateConversion` one of `hold`, `nearest`, `blend`. Every clip also stores `sourceRate` and `sourceFrameCount`. Width and height must be even and lie between 16 and 16384. In the interface only the presets can be chosen; a different size from a project file is kept as the entry "Project (W × H)".
- Invalid or missing values fall back to the defaults: Full HD, 24 fps, Hold, 8 bit, OCIO defaults. So older projects without `timeline` open unchanged, the format version stays `1`.
- The settings confirmed last are also stored under `timeline/defaultSettings` in the user settings and used for **New Project**.
- An OCIO config of your own can be set through the environment variable `OCIO`, e.g. `$env:OCIO = "C:\configs\studio.ocio"`.

The viewports mirror the current still or the current timeline frame. Hidden viewports get no running updates of GPU frames; when they are shown again the current frame is delivered. There are no tool previews (render outputs of a tool of its own) yet; the viewer shows effects, fades and transitions directly in the frame.

The timeline draws only visible time marks and updates the area of the playhead during playback instead of the whole timeline. While clips are dragged the video preview is updated only at the end; the decoder buffer prefers the newest frame, to limit additional latency.

## Project structure

```text
src/
  frontend/
    App/
      Audio/       Audio page: mixer panel (channel strips, master), level display, surround room (SpatialPanel,
                   SpatialViewport, SpatialProjection)
      Conform/     import, export and conform of a timeline (TimelineExchange, ConformDialog)
      ControlSurfaces/ choice of the control surfaces
      Scripting/   Python: ScriptRunner (process), ScriptConsole, TimelineScript and GraphScript (calls to the project), RenderJobs
      VideoOutput/ dialog of the video output
      Color/       Color page: ColorPanel (three zones, mapped to ColorGrade)
        Controls/  controls of the Color page: GradeValueRow, ToneWheelColumn, ColorWheel,
                   FineSlider, DragSpinBox, FineDrag (Shift fine mode), ToneBalance (wheel ↔ channels),
                   CompareControl (before / after / split)
        Looks/     LookMenu: copy / paste a grade, save and apply looks
        Scopes/    ScopesPanel (dock, reference stills), ScopeView (waveform, parade, histogram)
      Effects/     Effects page: library with search (NodeLibraryPanel), node graph (EffectNodeGraph, sizes in EffectNodeLayout), choice of clip (ClipTargetSelector),
                   generic parameter editor (keyframe diamonds, text, conditional controls), key strip (KeyframeStrip),
                   curve editor (KeyframeCurvePanel), shapes and strokes (Roto/: RotoPanel, ShapeProperties, StrokeProperties, RotoEditor), focus picker (FocusPicker), expressions (ParameterLinkDialog),
                   node search (NodeSearchPopup, NodeUsage), curve plot of the math node (CurvePlot); effects panel of the left panel (TimelineEffectsLibrary)
      Inspector/   Inspector of the chosen clip (ClipInspector), of the chosen fade or transition (EdgeEffectPanel)
      Theme/       AppTheme: Fusion style, palette, one stylesheet for all controls; UiMetrics: sizes from the type
      Workspace/   pages (WorkspacePage), page bar (PageBar), lower area (WorkspaceArea), icon menu
                   (SideRail), left panel (LeftPanel), scrolling areas (ScrollPanel), SVG icons
      Media/       ProxyMedia: proxies of the project, switch, background job
      Project/     project file (.yosuvfx, older .fxstudio are read) with timeline settings, 3D settings and TimelineProcessing
                   (grade, effects, audio mix); TimelineComposer (composition of a timeline frame for viewer and export)
      Settings/    settings dialog: timeline format (TimelineSettings), shortcuts, 3D defaults
                   (Scene3DSettings, page "3D"), memory (MemorySettings, page "Memory")
      Shortcuts/   JSON configuration and registration of the shortcuts
      SourceMonitor/ source monitor (SourceMonitor) with a small timeline (SourceRuler)
      Timeline/    timeline data model, hot data as SoA (TimelineLanes), pairing picture ↔ sound (TrackPairing), track headers (TrackHeaders), rows and channels (VisualRowMap), zoom (TimelineScale), cuts and trims as data (TimelineEdits), history (TimelineHistory, TimelineChange), snapping (Tools/TimelineSnapEngine), timeline widget, markers (MarkerDialog), rules for fades and transitions (TimelineEffectRules)
                   and the interface PlaybackClock
      Transport/   J-K-L, jog and timecode entry (TransportControl), TimelineAudioClock (mixer as master clock)
      Viewer/      picture display (ImageViewer: zoom/pan, overlays, split picture), video picture at the playhead (VideoPreview), trim preview (TrimPictures), handles (ViewerOverlay, MaskOverlay, BezierOverlay, PaintOverlay), tool bar (ViewerTools),
                   partner decoder for transitions (PartnerFrameSource), decoders of the media nodes (MediaFrameSources), LayerPrefetch, FrameHold
      MainWindow.* window, docks and connections of the modules
  backend/         modules by subject, subfolders by task (details: docs/ARCHITECTURE.md)
    Animation/     KeyframeTrack: keys of a value (effects and audio positions)
    Text/          TextSetting (setting text), TextLayout (atlas), GlyphField (distance field of a letter), TextProgram (parameters of the kernel, CPU reference), TextOutlines (outlines for Text 3D)
    Audio/
      Decode/      AudioSourceReader (FFmpeg, seekable), AudioFileDecoder (whole file, probe)
      Stream/      AudioStream (ring per clip), AudioStreamWorker, SequentialClipReader and OfflineMix (export), AudioPeakCache (waveform)
      Spatial/     SpeakerLayout (channels, masks, downmix), SpatialTrack (position with keys), SpatialPanner (VBAP),
                   BedRouter (multichannel files), BinauralRenderer (headphones), HeadModel (calculated standard head), SofaFile (loads an HRTF)
      Mix/         AudioMix (track gain, mode, pan, position, LFE send, mute, solo, master, layout), AudioMixdown (mix plan and function)
      Master/      LFE filter, band limit, true peak limiter and loudness (BS.1770-4) behind the mix bus
      Playback/    AudioMixer: timeline mix through QAudioSink, played samples as clock; DeviceLatencyEstimator;
                   ShuttleAudio and GrainStretcher: sound at every other speed than 1×
    Concurrency/   handover between threads without locks: StageQueue, IndexPool, WakeSignal; Parallel (thread pool)
    Conform/       exchange formats (EDL, AAF, FCPXML, OTIO) through a common model (ExchangeTimeline), MediaMatcher, OriginalProbe
    ControlSurface/ Mackie Control and Tangent: protocols, connections, SurfaceInbox (to the interface without locks)
    OpenFx/        OfxLibrary (search in a process of its own), Host/ (interfaces of the standard), OfxFrames (which other frames a plugin needs), OfxRenderer (thread of its own)
    VideoOutput/   VideoOutput (clock, sound, timecode), VulkanOutputPacker, Devices/ (NDI)
    Memory/        MemoryTierManager (RAM budget of the caches), ScratchFile and ScratchSpace (paging out)
    Color/         ColorManagement: OpenColorIO config, color spaces, pipeline stages, shaper LUTs,
                   OCIO GPU shader as data (ColorGpuShader); CubeLut (.cube)
      Signal/      VideoSignal (transfer curve and primaries), SignalLimit (legalizer), VideoScopes (measurement)
    Captions/      subtitles: CaptionTrack, CaptionText (SRT, WebVTT), CaptionReader (streams, CEA-608 / 708),
                   Cea708Decoder, CaptionPicture (graph of a subtitle)
    Effects/
      Catalog/     EffectCatalog + Library/ (per category), NodeSearch (search index)
      Stack/       EffectStack, EffectChain (passes, CPU reference), EffectKeyframes (keys, interpolation),
                   MathCurve (function as a program for CPU, GPU and plot), ParameterLinks (expressions),
                   AlphaState (premultiplication), MatteRequest, PlateRequest
      Kernels/     CPU reference per subject (merge, glow, masks, keying, Pixel Math) and GlowBuilder, KeyingBuilder, MaskPathProgram,
                   OpticalFlow, VectorBlur (passes and reference)
      Motion/      Retime (which frames a retime reads)
      Roto/        BezierPath, RotoShape (poses and time curve), RotoStroke, RotoDocument (layers), RotoMotion (tracker), PaintProgram (strokes in tiles)
      Defocus/     DefocusProgram (kernel parameters), FocusProbe (depth below the pointer)
      Warp/        WarpMesh and WarpGrid (mesh and keys), WarpProgram (kernel parameters), CornerPin
      Channels/    ChannelRouting: what Shuffle and Channel Copy connect; layerTap: a layer as a picture
      History/     GraphEditName: name of a graph edit for the Edit menu
      Templates/   titles and templates: StackTemplates, GraphWriter, TitleSection (takes out the old title)
      Grading/     ColorGrade (stages of a clip) of ColorCorrection, GradeCurves, GradeWindow, GradeQualifier and CubeLut; ShotMatch,
                   GradeCompare (before / after in the viewer), GradeLooks (saved looks)
      Composition/ ContactSheet, FrameComposition, CompositionLayer (layers of a frame: clip stages effects → grade → fades, transition (TransitionKind), timeline chain, canvas;
                   CPU reference of fit/mix), CompositionProgram and CompositionPlan (steps, tiles, picture memory)
    Scene3D/       3D path, pure C++ without Vulkan (details: chapter "3D path")
      Math/        Vec3, Mat4, TRS with pivot and rotation order
      Model/       Scene3D (SoA tables), MeshData + primitives, Camera3D, Merge3D, Hash64
      Import/      CoordinateConvention, SceneImporter (OBJ; FBX optional), UsdAddon (loads the USD add-on), SceneAssetCache
      Graph/       SceneParameters (values of the 3D nodes), SceneRecipe, SceneEvaluator
      Render/      SceneFrameData (GPU blocks), Render3DCache, ViewportOverlay, RayTree and PathScene (path tracing)
    Geometry/      Transform2D: position, rotation, scale and anchor as a matrix, the only place for it; PictureWindow: scaling mode and pixel aspect ratio, canvas → source in one matrix
    Matting/       AI mattes: MatteNetwork (inputs of a model), MatteEngine (ncnn, the only place)
    Keying/        TemporalPlate: clean plate from neighboring pictures (CPU)
    Footage/       FootageReader: pictures of a file for background analyses (grayscale or color)
    FrameAnalysis/ FrameAnalyses (facade for viewer and export), AnalysisSource (worker, cache, computing ahead),
                   MatteAnalysis, PlateAnalysis
    ImageIO/       ExrFile (EXR with layers and parts, OpenEXR optional), ImageSequence (numbered files), MediaAddress, StillImageReader
    Tracking/      motion trackers: Model/ (matrices, track, parameters), Estimate/ (pyramid, flow, RANSAC/Huber),
                   Analysis/ (analysis, cache, worker), Keys/ (smoothing, key reduction, markers), Camera/ (3D camera and object)
    Proxy/         ProxyFile (place, size), ProxyTranscoder (half resolution, intra pictures only)
    Time/          RationalTime, FrameRate, frame mapping (pure C++); TimeText (timecode)
    Viewer/
      Decode/      FFmpegVideoDecoder (thread), VideoStreamDecoder, HardwareDecoding, FrameMemory, DecodedFrameQueue (prefetch),
                   GopCache, DecodeResolution (bit flags, Auto resolution), VideoProbe, QuickTimeAlpha
      Display/     VulkanVideoViewer (widget shell)
    ImageRendering/ CPU picture conversion, render fallbacks, frame blending, channel view
    RenderCore/
      Device/      shared device (VulkanContext), GLSL compiler at run time (VulkanShaderCompiler)
      Frames/      frame descriptors, FrameBufferAllocator, zero-copy pool (VulkanHostFramePool)
      Upload/      upload worker (VulkanFrameUploader), VideoConvertSetup
      Color/       color pipeline LUTs (VulkanColorLut), OCIO shader resources (VulkanColorStages)
      Effects/     effect passes (VulkanEffectProcessor), static masks in GPU memory (VulkanMaskCache)
      Display/     viewport window (VulkanVideoWindow), VulkanVideoSettings, VulkanScopeMeter
      Simulation/  states, course of the solvers, drawing, forces on rigid bodies (BodyProbe); beside it Particles/, Volumes/, Liquid/, Granular/, Deformable/ with one solver each
      PathTracing/ path tracer: PathTracer (thread, results), PathRender (one picture), RayStructures (trees), PathPipelines
      Scene3D/     3D renderer (VulkanSceneRenderer), host source of the Render 3D pictures (SceneFrameSource)
    Export/
      Format/      codec catalogs (ExportFormat, AudioExportFormat)
      Encode/      VideoEncoder (interface) with FFmpegVideoEncoder (choice of encoder) and ExrSequenceWriter, audio files (AudioFileEncoder: PcmFileWriter for
                   WAV/ADM/AIFF, otherwise FFmpegAudioEncoder), sound track of both (FFmpegAudioTrack)
      Audio/       AudioExportJob: audio export with stems on a thread of its own; AdmDocument (BS.2076)
      Render/      Vulkan export renderer
    Shaders/       Vulkan shader sources, separate from the C++ classes; Effects/ = includes of working_effects.comp
  addons/usd/      the USD add-on, a library of its own that is not part of the program
cmake/FXSources.cmake source groups per module and task (the only list of the source files)
cmake/vcpkg-ports/ overlay ports with MinGW patches (OpenColorIO, OpenUSD, OpenVDB, TBB, Alembic, Clipper2, glslang …)
cmake/FXLibraries.cmake finds and links the libraries for picture, 3D and simulation (FX_OCIO_TARGET, FXScene3DLibraries, FXOpenVdb, FXAlembic)
cmake/FXPackage.cmake program files, installation, installer; CheckPackage, WriteNotices, WriteShortcuts, CheckMetal are its scripts
packaging/         EULA, installer for Windows, Info.plist and entitlements for macOS
licenses/          license texts and components.json (table of all libraries delivered)
tools/             tools that write files of the source tree (sounds, icons, AAF dictionary); exact_shader forbids drivers to rearrange the arithmetic of a shader, so that runs stay bit-identical; neutral_paths takes user names out of binaries
resources/         scripting/ = Python module yosu and examples; Qt resources (branding, source of the export shader); models/ = MODNet for ncnn; audio/library/ (164 synthesized sounds, 15 pieces of music with stems)
config/            runtime configuration
docs/              architecture, user guide and this manual
tests/             tests by area: Audio/ (mixer, import, streaming, surround, Audio page), Effects/, Export/ (formats, render paths,
                   audio export, GPU export), FrameAnalysis/, Matting/, Image/ (with EXR), Project/, Scene3D/ (3D without and with a GPU), Settings/, Time/,
                   Timeline/, Tracking/, Viewer/, Conform/ (exchange formats), Extensions/ (Cryptomatte, OpenFX, Python);
                   Support/ (media files with a known signal), Assets/Scene3D/ (OBJ and USD test files), Assets/Transitions/ (test pictures and
                   transition scenarios), FXTests.cmake (test targets)
```

More about dependencies and about adding modules is in [`docs/ARCHITECTURE.md`](../ARCHITECTURE.md).

## Libraries

All libraries come from vcpkg (`vcpkg.json`, overlay ports in `cmake/vcpkg-ports`) and lie as DLLs beside the program; there is no copy of them in the source tree, except for the headers of OpenFX. `cmake/FXLibraries.cmake` finds and links them. If one is missing the configuration stops.

| Library | Task |
| --- | --- |
| OpenColorIO | color management |
| OpenEXR, Imath | reading and writing EXR (half/float, AOVs, deep) |
| OpenUSD (`libusd_ms.dll`) | only in the free USD add-on: import of `.usd`, `.usda`, `.usdc`, `.usdz` |
| OpenVDB, Alembic | volumes and meshes of the simulations |
| Jolt, Clipper2, CDT | rigid bodies, Text 3D |
| FFmpeg, libmysofa | media, heads of your own for headphones (HRTF) |
| ncnn, glslang | mattes, shaders at run time |
| TBB, zstd, libdeflate, openjph … | needed by the others |
| ufbx (only with `-DFX_UFBX_ROOT=<folder>`) | FBX import |

- **Licenses:** `licenses/components.json` names every DLL of the package, the texts lie beside it. Packing stops if one is missing.
- **OpenUSD:** the port `cmake/vcpkg-ports/usd` builds only the core (one DLL, without Python, imaging and tools) and carries the changes for LLVM-MinGW as a patch. USD looks for its schemas in the folder `usd/` beside the DLL. It is not part of the program: the target `package_usd_addon` makes the add-on.
- **TBB:** two patches for MinGW, `mingw-itt-sync-name.diff` and `mingw-load-library-flags.diff`.
- **New library:** an entry in `vcpkg.json`, the link in `cmake/FXLibraries.cmake`, entry and text in `licenses/`.
