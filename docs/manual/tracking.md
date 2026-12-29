## Tracking: Camera Tracker (2D)

The **Camera Tracker (2D)** (internal id still `transform.tracker`, so projects stay loadable) measures the motion of a clip and passes it on to Transform and Merge nodes through the motion port. It is built in five stages.

### Stage 1: data model and time base

- Per frame, at the exact frame rate, it stores: shift, rotation, scale, shear, perspective, the matrix and a confidence.
- The analysis can be limited to a region or a mask.
- The result becomes keyframes, with smoothing, key reduction and the mode "remove shake only".
- With low confidence and at scene cuts the tracker sets markers. They appear as a colored band on the clip, have a tooltip and are saved in the project.

### Stage 2: robust core

- Optical flow on a grid over several pyramid levels, with subpixel accuracy.
- Then RANSAC and a Huber estimate for the models translation, TRS, affine and perspective.
- At cuts, in dark or blurred pictures and with too few vectors the confidence drops. The motion is then interpolated, held at a cut, and a marker is set.

### Stage 3: performance

- The analysis runs in the background, the interface does not block.
- The result is saved as a cache in the project. Only frames whose source, region, mask, model or settings changed are measured anew.
- Cancelling and resuming works, the progress is shown.

### Stage 4: node graph

- Motion data has a connection type of its own, **Motion**. Wrongly connected cables are refused.
- The Transform node offers:
  - match move and stabilize (inverted), with an adjustable share;
  - the edges Transparent, Clamp, Mirror and Crop (with automatic zoom);
  - a bilinear or bicubic filter. When shrinking, the kernel averages over the footprint of the output pixel: the Jacobian of the homography gives the number of covered input texels per axis, up to 8 × 8 bilinear taps lie there (anisotropic, also under perspective). 1:1 and enlarging stay one sample, bit-identical to before. Mipmaps would be wrongly spent here: the pictures change every frame, a mip chain would have to be built anew per frame.
- Merge can carry its foreground along with the motion.
- Consecutive transformations are combined into one single computing step. Match move followed by stabilize gives none at all. The chained matrix is scaled with |m₈| instead of m₈, so that the sign for the `Z > 0` test is kept.

### Stage 5: interface and tests

- Below the parameters of the tracker lies an analysis area with:
  - **Analyze**;
  - **Cancel**;
  - **Apply Keys**: new keys from the cache, without a new measurement;
  - **Clear**;
  - progress and status.
- Model, smoothing and the key and marker options are parameters of the tracker node.
- The viewer shows the region with handles, the frame moving along and the vector field.
- Tests: `tracking_tests`.

### Code

- `backend/Tracking/Model`: matrices, track and parameters. These are pure data that the effect graph uses too.
- `backend/Tracking/Estimate`: pyramid, flow, robust estimate and picture quality.
- `backend/Tracking/Analysis`: analysis loop with cache keys per frame, luma reader and background worker.
- `backend/Tracking/Keys`: smoothing, key reduction and markers.
- `frontend/App/Tracking`: analysis area and viewer overlay.

### Source input: what a tracker analyzes

Both trackers, (2D) and (3D), have a picture input **Source**. Exactly the footage that arrives there is analyzed (`TrackSource`, `backend/Effects/Stack`). The same rule holds for the analysis, the Node Viewer and the info rows:

- **Media In** (or Source open): the source of the clip, as before. Older projects stay valid that way.
- **Media node**: its file from the media bin, with that file's time base and its *Time Offset*. So a shot can also be tracked in a composition clip.
- **Effects between them** (Media → Blur → Source): the footage before them is analyzed; the effects do not enter the analysis. The info row says so.
- **Refused with a reason**:
  - generators (Background, Render 3D …)
  - Media In of a composition clip, because that is an empty picture
  - media that are not in the bin
  - missing files

  The reason is in the tracker panel and the status bar. Formerly "Not analyzed yet" hid every error message.

If a tracker is inserted through "Add" with a node chosen, it hangs itself with Source on the picture at that place. It never gets into the picture path, so Media Out stays unchanged.

A reported case: a ProRes 422 HQ shot from the Explorer lay in a composition clip, the tracker had no picture input. So it read the empty Media In, and the error message was hidden. Now you wire the media node of the shot into Source. That is tested in `tracking_tests` (`testProResShot`: read, track, and as a media node in a composition clip with an offset, 0.29 px) and in `camera_tracking_tests` (`testTrackSource`).

## Planar Tracker

Follows a flat surface (screen, sign, wall) between four corners. The result is, per picture, the four corners and the 3 × 3 matrix as keys.

1. Add the node **Planar Tracker** and drag the four corners onto the surface in the viewer. The picture on which that happens becomes the reference picture.
2. If something passes in front of the surface, make a Bézier polygon with **Occluder Mask**; what it covers does not count. The tracker recognizes smaller occlusions itself.
3. **Analyze** computes the whole clip on a worker, forwards and backwards from the reference picture.
4. Connect a **Corner Pin 2D** at the port *Tracker*, or put the keys down as a node of their own with **Export Corner Pin**. Transform and Merge take the matrix through their motion port.

**Computation:** from picture to picture a pyramidal Lucas-Kanade flow runs on a grid of points of the surface, from which RANSAC estimates the homography. *Track Against: Previous + reference frame* then aligns every picture with the reference picture (inverse compositional, robust weights, compensation of brightness and contrast); so no drift arises. Below *Minimum Confidence* the picture counts as hidden: its corners lie between the neighbors, in the viewer they are dashed.

**Prefilter:** if the light changes only on a part of the surface, compensating over the whole surface is not enough. *High-pass* removes slow changes of brightness. *Local contrast* also normalizes every neighborhood to mean 0 and spread 1, so the comparison is a ZNCC per window: shadow edges, flicker and gradients drop out. The grain is measured, slightly smoothed and not amplified in flat areas. The default is *None*.

| Synthetic surface, 480 × 270 | largest error of a corner |
|---|---|
| against the reference picture, 41 pictures | 0.03 px |
| picture to picture only | 0.17 px |
| light falls on 40 % | 0.02 px |
| a block moves across the surface | 0.07 px |
| two thirds hidden, with mask | 0.38 px |
| six pictures hidden entirely | 0.04 px, found again afterwards |
| shadow edge, flicker, gradient and 3 % grain, without prefilter | 98 px (lost) |
| the same with *High-pass* | 2.2 px |
| the same with *Local contrast* | 0.85 px |

**Limits:** the surface must be flat and have texture. Reflections that cover most of the surface need a mask.

## Camera Tracker (3D)

The **Camera Tracker (3D)** (`scene3d.cameraTracker`, library 3D → Camera) solves the real camera from a clip: position, rotation and focal length per frame and optionally the lens distortion. The result is the data package **CameraTrackData** at the output **Camera Track**. A cable into the optional input **Track** of a Camera 3D moves this camera; through Camera Manager and Render 3D the scene then renders through the solved camera. Without a tracker cable nothing changes at Camera 3D, neither recipe nor hash.

```text
Media In / media node ──Source──> Camera Tracker (3D) ──Camera Track──> Camera 3D [Track] ──> Camera Manager / Render 3D
                                    ▲ Analysis Mask (exclude moving objects)
```

### Phase 1: features and segments

- Shi-Tomasi corners (structure tensor over integral images, non-maximum suppression, minimum distance by an occupancy grid) are followed from frame to frame with pyramidal Lucas-Kanade. Every track has a forward/backward check (deviation above *Round Trip* → discarded) and a texture threshold.
- An F-matrix RANSAC check between two frames removes tracks on independently moving objects as soon as the camera moves measurably.
- **Analysis Mask**: no features arise inside the mask (or outside, depending on *Mask Mode*); a track that runs into it ends. So people and vehicles stay out of the solution.
- **Hard segment borders**: a cut (tracks break off and the histogram jumps or the pictures no longer correlate), dark or blurred frames and too few tracks end the segment. After that a new one begins with features of its own. Every segment is solved and aligned separately. Cuts set **SceneCut** markers, gaps **Tracking** markers with the reason ("too dark", "blurred", "too few features").

### Phase 2: camera solve

- **Lens**: focal length, filmback, pixel aspect and camera profile (the presets of the Camera Manager) are start values. *Focal* = *Fixed* holds the focal length, *Solve* optimizes it.
- Per segment: keyframes by picture motion (*Keyframe Spacing*), start pair by the essential matrix (RANSAC, Hartley normalization, cheirality), triangulation (DLT, minimum angle 1°), resection of further keyframes (6-point DLT with RANSAC, then robust Gauss-Newton), regularly and at the end **global bundle adjustment** (Levenberg-Marquardt, Huber, Schur complement, optionally with intrinsics). After that all other frames are resected against the finished points.
- **Reprojection error** in total, per frame and per track. Tracks above *Outlier Threshold* are removed and the solution is adjusted anew. Frames with too large an error carry the flag *HighError* and a lower confidence.
- **Without parallax** (a pan on a tripod) the segment is solved as a nodal pan: rotation only, points at a fixed distance.
- **Focal length in a nodal pan:** without parallax there is no depth, but there is the rotation. The start value is always the given focal length with filmback, pixel aspect and camera profile. With *Focal* = *Solve* and a pan of at least **12°** (`CameraTrackSegment::MinimumNodalFocalPan`) the focal length is estimated from the rotation too (a second bundle adjustment only over rotation and focal length; accepted if it stays within ¼–4× of the start value and does not raise the error). Otherwise the start value stays. Every segment carries where the focal length came from (`CameraFocalOrigin`: *Fixed*, *Solved*, *StartValue*), the focal length in mm and the pan angle; the status of the panel names them, e.g. "Segment 1 (nodal pan 6°): focal length could not be solved without parallax, start value 35 mm used (profile/filmback)".

### Phase 3: distortion and alignment to the world

- **Distortion**: *Off*, *Fixed* (k1, k2, p1, p2 as values), *Solve k1*, *Solve k1 + k2*, *Solve all* (radial + tangential, Brown-Conrady). While solving, points are triangulated anew between the rounds of adjustment, so that the distorted margins enter the estimate too.
- **Alignment to the world** per segment, without a new analysis (a change aligns anew at once):
  - *Ground*: *Auto* (RANSAC on the dominant, roughly horizontal plane), *Points* (three marked points), *Off* (camera up).
  - *Origin*: a marked point (dropped onto the ground), otherwise the foot of the first camera.
  - *Axis*: a marked point gives +X, otherwise the right direction of the first camera.
  - *Scale*: two points and their distance in m, otherwise *Camera Height* above the ground, otherwise 10 m of mean depth.
  - Points are chosen in the viewer by a click and given a role in the panel (Origin, X Axis, Ground A/B/C, Scale A/B).

### Phase 4: data package and track input

`CameraTrackData` contains per frame the transform (camera → world in the Camera 3D system), focal length (and with it the FOV), segment, flags, confidence, error and number of tracks; also the solved lens with distortion, the 3D reference points and the segments. It can be serialized as JSON (in the project under `"cameraTrack"`) and tested without an interface.

Camera 3D, **Track Mode**:

| Mode | Effect |
|---|---|
| **Follow track** | The solved pose replaces translate/rotate; the focal length follows the solved angle of view (also with another filmback and film fit). |
| **Track + Offset** | Track · own transformation (with pivot): e.g. to shift the camera a little afterwards. |
| **Baked keyframes** | The track is ignored; the camera plays its keys. **Bake to Keyframes** in the panel writes TX/TY/TZ, RX/RY/RZ (continuous Euler angles in the rotation order of the camera) and focal length as reduced keys, with a solved distortion also k1, k2, p1, p2 (Lens Distortion becomes *Manual*), and sets the mode. Keys outside the solved range stay. |

**Lens Distortion** (Camera 3D, parameters *Lens Distortion*, *K1*, *K2*, *P1*, *P2*):

| Mode | Effect |
|---|---|
| **From track** (default) | With a tracker cable (Follow/Offset) the camera takes the solved distortion of the tracker; without a cable, on bypass or with *Baked keyframes* none. |
| **Manual** | Your own values K1, K2 (radial), P1, P2 (tangential), can be animated; independent of the track. Bake writes the solved values here. |
| **Off** | A pinhole camera, even if the track has a distortion. |

**Render 3D applies the distortion of the active camera**, so that CG elements sit exactly on the distorted plate: the scene is rendered with **overscan** (filmback and pixel size grow by the same factor, the focal length stays; the factor is enough that no margins are empty after distorting, at most 2×), then a pass **LensDistort** (kernel 24, Brown-Conrady like the solver, bicubic, bilinear in the simplified view) distorts the render to the timeline format; only then it comes over the background. Cards (Convert to 3D) are distorted too. Without an active distortion no pass arises and the recipe stays bit-identical. Assumption: the tracked clip has the aspect ratio of the timeline (as with the angle of view).

A tracker that is **connected but not yet analyzed** (or one without a single solved frame) changes nothing: the camera keeps its own values, picture, hash and 3D view stay as without a cable. Only after the analysis the track leads. Frames without a solution (gap, cut, outside) then deliver **no picture** in the 2D picture with Follow/Offset (Render 3D transparent, like a gap in the Camera Manager). The **3D view is never blocked by that**: in a track gap it holds the camera at the nearest solved frame, and in a Camera Manager gap it shows the scene without the camera of the manager. In Follow mode the 3D viewer refuses gizmo drags at the camera with a note (the track would overwrite them; *Track + Offset* is for that). Only the active camera enters its track into recipe and cache key.

### Phase 5: interface, cache, viewer

- Below the parameters: **Analyze**, **Cancel**, **Clear**, **Bake to Keyframes**, **Undo Bake**, progress (tracking, then solving) and status (solved frames, segments, error, lens, origin of the focal length per nodal segment, notes).
- **Bake history in the project:** before every bake a snapshot of the channels it overwrites is taken (value and keys of the pose, focal length and distortion channels of every camera concerned) and saved at the tracker (`EffectInstance::bakeHistory`, JSON `"bakeHistory"`, `CameraBakeHistory`). Baking several times stacks up to 16 steps; **Undo Bake** takes them back one by one, also after a restart. Only the baked channels are restored: other changes since the bake (e.g. near clip) stay, deleted cameras are skipped and named in the status. A change of rate converts the keys in the history too.
- **Only what matters is computed anew**: features per frame with a chained key (source, source frame, analysis settings, mask hash); from the first changed frame tracking runs anew, after a cancel the next run goes on. The solve has a key of its own (features + lens/solve settings), the alignment too; a change of the alignment costs no solve.
- **Viewer overlay** (without helper nodes): features colored by error (green/yellow/red, gray without a solution), tracks, error lines (×4), floor grid, origin and axes (X red, Y green, Z blue) from the solved camera, status line.
- **Simplified/Final** stay separate: the analysis does not depend on the render quality, both paths read the same camera.

### Performance: measured, then rebuilt

Every run measures its phases (`CameraTrackTimings` in `FeatureTrackResult` and `CameraTrackRunResult`: reading + pyramid, detection, flow, epipolar RANSAC, cut test, solve, alignment). `camera_tracking_tests` (`testPerformance`) prints them and checks that the phases explain the running time (85–101 %). 960 × 540, 40 frames, 400 features, 16 threads, in ms:

| State | total | reading + pyramid | detection | flow | epipolar | solve |
|---|---|---|---|---|---|---|
| Before | 387 | 277 | 8 | 76 | 2 | 11 |
| Thread pool instead of threads per call | 145 | 61 | – | 56 | – | – |
| Pyramid without a copy, row pointers | 133 | 50 | – | 55 | – | – |
| LK window with common weights | **86** | 42 | 6 | 19 | 2 | 9 |

The solution is unchanged (40/40 frames, 0.167 px, 5.8 cm, 0.33°). What was rebuilt:

- **Thread pool (`Concurrency/Parallel`)**: `parallelFor` used to start new threads with every call (24 µs per call, thousands of calls per shot). Now there is a permanent pool (hardware − 1 threads). A job is published by a seqlock, the workers spin briefly and then sleep. Nested calls run inline, a second simultaneous caller alone. Overhead: 3.8 µs. `tracking_tests` (`testParallelPool`) checks 3000 bursts, nesting and 4 simultaneous callers.
- **Pyramid**: the picture is moved into the pyramid, not copied. Gradients and shrinking run over row pointers, clamping happens only at the edge. The computation is the same, the result bit-identical.
- **Lucas-Kanade**: the bilinear weights of a window are the same for all taps. `sampleWindow` computes them once and reads the target once per iteration instead of once per tap. Flow: 55 → 19 ms.
- **Cut test** (histogram + correlation) only when the tracks collapse; otherwise it is needless.
- **Reading ahead (`PrefetchFrameSource`)**: with real material a thread of its own decodes the next frame while the current one is analyzed (repetitions from rate conversion are skipped). The pictures are identical, jumps read directly. Measured with ProRes 422 HQ 1080p → 540p: decoding 2.2–2.8 ms/frame. With an analysis of equal length the frame costs 3.5 instead of 4.9 ms (71 %). Both trackers open their material through `TrackerResults::openFootage`.
- **Bundle adjustment**: it was Schur-reduced already. But the reduced camera system of a long shot is a band, because a camera shares points only with near keyframes. The Cholesky decomposition now works on the profile (first occupied column per row) and the Schur step fills only the lower triangle. Only exact zeros are left out, the result stays bit-identical. Measured with a 40 m move (600 frames, 128 keyframes): solve 1929 → 892 ms with a fixed focal length, 2785 → 1277 ms with a solved one.
- **Project file**: the feature points of a frame are saved as one Base64 block (id difference, x, y in 1/1000 px as zigzag varints). Older projects with lists of numbers still load. The tracker stores positions on the same 1/1000 px grid (`featureGrid`), so that a saved analysis comes back bit-identical and a resumed run goes on exactly there. Before that loaded features deviated by up to 0.0005 px. Size 370 → 228 KiB, saving 4.9 → 1.3 ms, loading 2.6 → 1.4 ms. It is serialized only when the project is saved.
- **Viewer overlay**: the geometry of a frame (grid, axes, tracks, error lines, features by color) is built once in picture coordinates and reused until analysis, frame, picture size, options, selection or threshold change. Pan and zoom only map it. Errors and tracks go through id lookups, no longer through a search per feature (before n² or n² × 12). It is drawn bundled with one pen per color. As LOD: below half size grid and tracks are without antialiasing and features are dots. Measured: 1.6 ms per paint, 2.1 ms while scrubbing (464 features).
- **Checked, without rebuilding:**
  - The overscan for Render 3D is already determined exactly from the distortion: the edge of the picture is walked along and extended by a margin for the filter taps.
  - Kernel 24 reads the render as a device image without readback.
  - Solve and alignment keys are chained (O(1)), a realign triggers nothing else.
  - The mask hash costs microseconds per frame.
  - Epipolar RANSAC costs 2 ms per 40 frames.

### Interface, viewer and threads during the analysis

What was followed is the path playhead → `updateMaskOverlay` → overlay → ImageViewer → Vulkan window, plus the threads of the analysis.

- **Threads:**
  - Pool workers, tracker workers (2D and 3D) and reading ahead run below normal priority (`lowerThreadPriority`; Windows below normal, macOS utility QoS, Linux nice 5). So an analysis on all cores displaces neither GUI thread nor playback.
  - The decoder of the tracker uses at most 4 threads instead of all 16. Measured with ProRes 422 HQ 1080p → 540p: 3.2 instead of 2.5 ms per frame, with reading ahead 3.7 instead of 3.5 ms. The other cores stay free for the playback decoder.
- **Overlay in the GPU path:** it is a picture the size of the window, painted on the CPU and uploaded. `refreshOverlay` now joins all requests of a turn of the event loop into one redraw; frame, selection, panel options and drag often asked several times per turn.
- **Overlay cache:** `setAnalysis` came with every viewer update and used to discard the cached geometry; now that happens only with another analysis. A paint costs 1.6 ms, 2.1 ms while scrubbing (464 features).
- **CPU path of the viewer:**
  - The picture is scaled once per picture and size; pan, overlay and cursor repaints only blit it.
  - Zoomed in strongly, only the visible part is drawn.
  - The checkerboard is a single tiled brush instead of a `fillRect` per 16 px tile.
- **Per frame in the GUI thread:**
  - The 3D tracker controller checks the alignment without a copy of the effect stack (`CameraTrackResults::needsRealign`).
  - The info rows of the Node Viewer are set anew only when they changed (rich text layout and relayout), and not at all while hidden.
- **Stalls on the GPU:**
  - *Render 3D:* retired pictures used to be reused after `vkQueueWaitIdle` on both queues. That stopped the calling thread as long as any work ran. Now a fence behind an empty submit marks the point per queue; it is polled, not waited for.
  - *Swapchain:* the viewers present with MAILBOX if available (FIFO as fallback, 3 pictures). With FIFO each of the two viewports could block the GUI thread until the next VSync, because both present from it.
  - *Checked, unchanged:* the viewer waits only for the fence of its own slot (2 frames in flight). The LUT and OCIO uploads wait synchronously, but only when the color changes.
- **Event queue (checked):** the progress of the trackers comes at most every 40 ms. Update requests of the Vulkan windows are joined, reading ahead sends nothing. Audio reports only changes of state. There is no flood.
- **Node Viewer:**
  - The info rows are optional: **Info** in the head or **×** at the rows; the choice is remembered (`nodeViewer/showInfo`).
  - They are at most 120 px high and scroll beyond that.
  - Enlarging was blocked because the minimum widths added up too far:
    - the info table without line breaks (e.g. a long source path), visible only with a picture;
    - the note in the mode bar;
    - the wide view mode combo;
    - 320 px of ImageViewer.
  - Title and mode bar lie in a horizontally scrolling row (`ScrollPanel::Kind::Row`), notes wrap; the viewer needs at least 200 × 72 px. The splitter moves in both directions.
- Tests:
  - `timeline_widget_tests`: info on and off by × and Info, rows stay up to date; minima ≤ 220 px, splitter in both directions.
  - `camera_tracking_tests`: overlay cache over repeated `setAnalysis`.
  - `vulkan_scene_tests`: reuse through fences.

### Limits

- The distortion in Render 3D needs a `SceneHost` to be set (app, export; in pure recipe tests without a host no LensDistort pass arises) and holds for the whole render: a change of camera in the Camera Manager also changes the distortion, nothing is mixed.
- Nodal segments solve the focal length only from a pan of 12° on; scale and origin come from *Camera Height* there.
- Bake bridges gaps by interpolating the keys. The bake history is a history of the tracker, not the global undo of the program.
- The analysis runs on the CPU (several threads) in the background; very long shots are limited to at most 150 keyframes per segment.

### External shots (dragged from the file manager)

- **Import on drop:** a file dragged from the Explorer straight onto a video track used to be refused ("not available in the project bin"). Now the timeline imports it first through its import handler (`TimelineWidget::setMediaImportHandler`). MainWindow sets it to `importMediaPath`: bin entry, exact time base and length from the container. After that the clip is placed like one from the bin. Dropping the same file a second time does not import it again.
- **Rotation:** phone recordings carry their rotation as a display matrix. The viewer shows them upright. The reader of the tracker (`LumaFrameReader`) used to ignore it and analyzed the picture lying down: regions and tracks did not fit the picture. Now it rotates the picture exactly like the viewer (`rotationDegrees`, 0/90/180/270°; ProRes without rotation, as in the ProRes decoder). The rotation enters the identity of the source, so the cache key too.
- **Millisecond time base:** if a file has no valid frame rate, the reader reads it with ms ticks. The distance from which it seeks instead of reading on sequentially is then counted in stream frames. So it no longer jumps at every frame (`sequentialLimit`).
- Tests: `tracking_tests` (`testExternalShots`: 90° matrix upright and pixel-identical, ms ticks with at most one seek, error below 1 px) and `timeline_widget_tests` (`testExternalDropImports`).

### Code

- `backend/Tracking/Camera`: `CameraTrackData` (package, JSON), `CameraTrackerParameters` (value indices, settings with hash), `CameraGeometry` (pose, lens, Euler, eigen/SVD), `EpipolarGeometry` (F/E RANSAC, triangulation, resection), `FeatureTracker`, `CameraSolver` (keyframes, bundle adjustment, nodal), `CameraAlignment`, `CameraTrackAnalyzer` (stages, keys, worker thread), `CameraTrackBinding` (track → Camera 3D values, bake curves).
- `frontend/App/Tracking`: `CameraTrackResults` (job, result, markers, bake, without widgets), `CameraTrackerPanel`, `CameraTrackingController`, `CameraTrackOverlay`.
- `backend/FrameAnalysis/FootageMask`: the mask of a tracker from the material (keys, AI matte, shapes).
- Tests: `camera_tracking_tests`, `object_tracking_tests`.

## Object Tracker (3D)

The **Object Tracker (3D)** (`scene3d.objectTracker`, library 3D → Camera) solves the motion of a rigid object in the picture in all six degrees of freedom: position and rotation per frame. Its pink output goes into the input **3D Track** of Mesh 3D, Text 3D, Light 3D or Convert to 3D; what hangs there moves with the object.

```text
Media In ──Source──────> Object Tracker (3D) ──3D Track──> Mesh 3D / Text 3D / Light 3D / Convert to 3D ──> Render 3D
Roto / key / AI matte ──> [Object Mask]
Camera 3D (optional) ───> [Camera]
```

- **Computation:** an object in front of the camera is the same as a camera moving around the object. So the tracker uses features, RANSAC, resection and bundle adjustment of the [Camera Tracker (3D)](#camera-tracker-3d), with cache, cancel and resume, overlay and panel. Features arise only inside the mask.
- **Flat objects** (signs, displays): their essential matrix is not determined. If a homography explains the start pair, the solver works out its two possible solutions over the whole segment and takes the one with the smaller error. That holds only with a fixed focal length.
- **Object Mask:** shapes, roto, luma/chroma key or AI Core Matte. The mask is computed from the material itself at the size of the analysis (`FootageMask`). That also holds for the masks of the other trackers. If a picture of the mask is missing, the analysis stops with the reason.
- **Camera:** the Camera 3D that filmed the picture (a tracked one too). It gives focal length, distortion and its place per frame. Without a cable the lens of the node and the camera of a scene without Camera 3D (0, 0, 5) hold. An animated focal length counts with its value at the first frame.
- **Axes of the object:** the origin is the median of the points or a marked point, the axes are those of the camera at the first frame. Two points of known distance or *Object Distance* give the scale (5 m: without Camera 3D the object lies in the origin of the scene).

### Input 3D Track

| Value | Effect |
| --- | --- |
| *Track Mode* = Match Move | moves with the track |
| *Track Mode* = Stabilize | takes back the motion since the first solved frame |
| *Track Offset X/Y/Z* | offset in meters along the axes of the track |

- The track is a row *Transform 3D* above the node in the scene recipe: no further pass, no further picture. The node's own values stay what the handles of the 3D view edit.
- A **Camera Tracker (3D)** fits into the input too. Without a Camera 3D on the same track the node then stands before the fixed camera in the filmed world. If a Camera 3D follows the track, the world already stands still: Match Move changes nothing, Stabilize holds the node fast in the picture.
- If the object is not solved at a frame, the node does not appear there; the 3D view shows the nearest solved place. A tracker without a result or on bypass changes nothing, not even the hash.

### Accuracy and limits

Measured in `object_tracking_tests` against the known motion, largest error over all frames: box with 0.2 px of noise and 5 % outliers 0.23° and 8.5 mm at a distance of 3.5 m, flat sign 0.52° and 5.8 mm, rendered pictures (640 × 360, box before a still wall) 1.9° and 3.2 cm. The solve takes about 50 ms, the analysis of the pictures 4.9 ms per frame.

- The smaller the object in the picture, the worse the solve separates rotation and depth.
- After a cut or dropout a new segment begins; the axes of the object then align with the camera anew.
- Deformable objects are not solved.
