## Effects (GPU compute)

```text
EffectCatalog (library, by category; Library/*.cpp per category)
   │  EffectDefinition: parameters (data) + build(values, {frame, totalFrames}) → EffectPass(es)
   ▼
EffectStack (graph of a clip: nodes with id, values, on/off, input, position; Media In/Out; JSON in the project)
   │  chain(EffectContext) – per frame, whole effects or none
   ▼
EffectChain (passes: kernel + parameter floats; no upper limit)
   │
FrameComposition (per frame: clip chain, optional partner clip + chain + share,
   │              timeline chain, canvas) – built by TimelineComposer::compose()
   ├─ GPU: VulkanEffectProcessor ── working_effects.comp (one dispatch per pass, ping-pong)
   │        viewer: in the upload worker after the YUV conversion (stage 0 before it)
   │        export: between pass 0/2 and pass 1 of video_export.comp
   └─ CPU: applyReference() – the same mathematics, only without Vulkan and for tests
```

| Category | Effects | Kernels |
|---|---|---|
| Color | Color Correction (as a node: exposure, contrast + pivot, saturation, slope/offset/power, lift, soft clip + clip level; the same mathematics as the grade of the Color page), Black & White (amount, tint) | ColorOps, Monochrome |
| Blur & Sharpen | Gaussian Blur (radius up to 1000 px, separable; from σ > 20 prefilter + stride taps; mask before or after the effect), Sharpen (unsharp mask), **ZDefocus** ([details](#zdefocus)) | BlurHorizontal/Vertical, Sharpen, DefocusCoc/Pack/Levels/Gather |
| Stylize | Film Grain (amount, grain size, animated/static), Vignette, **Lens Flare** (see below), **Glow** (threshold on the brightest channel or luminance, multi-level or one Gaussian, falloff curve by math node, anamorphic, color fringe, intensity, tint, mask) | Grain, Vignette, GlowExtract + GlowDown/GlowUp (or BlurHorizontal/Vertical) + GlowAberration + GlowComposite |
| Motion & Time | **Optical Flow, OpticalFlow Retime, VectorBlur** ([details](#optical-flow-retiming-and-vectorblur)) | FlowPair … FlowBlend, VelocityTiles/Spread, VectorBlur |
| Overlay | Color Overlay (color, opacity, normal/multiply/screen/add) | Overlay |
| Composite | **Merge** (background + up to 64 foregrounds + optional mask; 19 modes, transform of the foreground, channels, mix), **Switch** (one of up to 64 pictures), **Dissolve** (blend between neighboring inputs), **Contact Sheet** (all side by side), **Pixel Math** (formula per pixel over A and B), **Background** (constant color + opacity), **Premultiply, Unpremultiply**, **Media** (only by a drop from the media bin), **RotoPaint** ([details](#roto-and-rotopaint)) | Merge (+ Push/Source), PixelMath, Fill, Premultiply, MediaSource, Paint |
| Mask | **Rectangle Mask, Ellipse Mask** (center, size, rotation), **Roto** (animated Bézier shapes, open or closed, [details](#roto-and-rotopaint)), **Spline Mask** (3–8 points), each with feather, antialiasing, invert, opacity and an optional **Falloff** port; **Transform Mask** (offset in px and relative, rotation, scale); **Dilate / Erode (Mask Offset)** (−250 … +250 px, softness); **Math (Falloff)** (roll-off curve: linear, quadratic, exponential, logistic, own expression); **Invert Mask**. Every effect also has an optional mask input | MaskShape, MaskSpline, MaskPath (with curve program), DistanceSeed, DistanceFlood, DistanceMask, MaskInvert, MaskMix, MaskApply |
| Keying | **Image-Based Keyer, Clean Plate, Matte Refine, Color Unmix, Despill, Additive Keyer, Edge Extend, Luma Keyer, Chroma Keyer, AI Core Matte** ([details](#node-search-keying-and-premultiplication)) | ScreenMatte, MatteLevels, FillDown/FillUp, ImageKey, GuidedSolve/Mean/Apply, MatteRange, Unmix, Despill, AdditiveKey, EdgeExtend, MatteCombine, Keyer |
| Transition | Fade In, Fade Out (duration in frames, color). Not in the library of the Effects page: they come from the effects panel in the left panel as a clip fade (`fadeInFrames`/`fadeOutFrames`), `TimelineComposer` appends them behind the clip effects. Old projects with fade instances in the stack go on computing | Overlay |
| (clip edge) | **Cross Dissolve, Dip to Black, Dip to White, Wipe, Slide, Push** and the others between two adjoining clips of a track (drag and drop from the left panel, `Ctrl+D` = Cross Dissolve; [kinds of transition](timeline.md#the-kinds-of-transition)) | Fit, Mix |

- **One shader, many kernels:** `working_effects.comp` reads the source by `texelFetch` (binding 0), writes the target (binding 1, rgba16f or rgba32f as variants) and takes its parameters from a storage buffer (binding 2) from the offset in the push constants. Kernel 0 is the input stage of the viewer (LUT at binding 3).
- **Data instead of classes:** an effect is a description (parameters) plus a function that makes passes. New effects are an entry in a `Library/*Effects.cpp`; a new kernel also needs its computation in `Effects/Kernels` and as `Shaders/Effects/*.glsl` and one `case` each in `EffectChain::applyReference` and `working_effects.comp`.
- **Unclamped:** all kernels compute on unclamped float values; values above 1 are kept. Blur and sharpening compute premultiplied and with clamped edges.
- **Glow (`stylize.glow`, `GlowBuilder`):** glow in the unlimited working space, an HDR highlight of 50 shines 50 times as strongly as one of 1.
  - *GlowExtract* (kernel 11) takes everything above the threshold, measured at the brightest channel or the luminance (Rec. 709 or ACEScg), with a soft knee (Softness).
  - *Multi-level*: *GlowDown* (26) halves the light per level, *GlowUp* (27) sums the levels from coarse to fine. The weights fall exponentially (`Falloff`) or follow the **math node** at the falloff port. New levels join with weight 0, so the radius can be animated continuously. *Single Gaussian* uses the separable Gaussian.
  - *Aspect* compresses the light before spreading and stretches it afterwards, *GlowAberration* (28) shifts red and blue radially.
  - *GlowComposite* (12) adds light × intensity × tint premultiplied to the original and also covers transparent areas. Intensity 0 makes no passes.
- **Displace (`transform.displace`):** a map shifts the picture, as height (refraction at the slope) or as finished offsets; channels and strength selectable per axis.
- **Light Wrap (`key.lightwrap`), Edge Blur (`key.edgeblur`):** light of the background lies around the edge of the foreground; Edge Blur softens only the transition of the alpha, also in half-transparent inner areas.
- **Frame Hold, Time Offset:** hold or shift the time for everything before them in the graph.
- **The graph as a stack program:** `EffectStack::chain()` translates the graph (depth-first from Media Out) into a list of passes with two stack operations without a dispatch: **Source** makes the input picture of the chain (Media In) current again, **Push** puts the current picture on the hold stack. Kernels with `heldInputs()` read the topmost held pictures (top = binding 4 `secondImage`, below = binding 5 `thirdImage`) and take them off the stack; *GlowExtract* holds its input picture itself. A merge becomes: compute the background, Push, compute the foreground, *Merge*. A node with a mask: compute the input, Push, effect, Push, compute the mask, *MaskMix*. If a node feeds several inputs it is computed once: **Store** puts its picture into a slot, **Load** fetches it (both without a dispatch); after the last Load the picture is free. **Recall** makes a held picture lying deeper current again without taking it off the stack (keyers need their original several times). `VulkanMaskCache` also keeps static masks across frames. A simple graph without merge and masks makes exactly the passes it always did, without Source/Push. On the GPU (`VulkanEffectProcessor::runChain`) references count how long an intermediate picture is needed: the current picture, every stack entry and the held input picture have one each. With the last one the picture returns to the pool. Viewer and export run the same way (`recordComposition`); the fixed ping-pong path `record()` of the export is gone.
- **Merge (`composite.merge`, kernel 15):** foreground (A) onto background (B), premultiplied, in the float working space without clipping to [0, 1]. Modes: Over, Under, Add, Subtract (B − A), Multiply, Screen, Difference, Lighten (max), Darken (min), In, Out, Atop, Overlay, Soft Light, Hard Light, Divide (A ÷ B), Hypot, Mask (B in A) and Stencil (B outside A). Add is the Plus of other programs. **Foreground X/Y, Rotation, Scale** chain with a transform before them into one sampling; Red/Green/Blue/Alpha choose the channels, *Color Math* computes premultiplied or not. The separable modes use the W3C form `B·(1−a) + A·(1−b) + Blend`; where only one layer lies it is kept. **Mix** blends back to the background. A mask at the mask input limits the merge: outside, the background stays.
- **Several inputs:** once the foreground is taken, the merge shows another free input (**Foreground 2**, **3**, …). A cable let go on the body of the node takes the next free one; the background is not replaced any more. The foregrounds come on top in order with the same settings. **Switch**, **Dissolve** and **Contact Sheet** grow the same way. *Input* can be keyed: the switch jumps, the dissolve mixes inputs 1 and 2 half and half at 1.5. Only what can be seen is computed; an empty input is transparent. The contact sheet distributes the connected inputs row by row and keeps their aspect ratio.
- **Masks (category Mask):** **Rectangle Mask** and **Ellipse Mask** (center X/Y and width/height relative to the picture, rotation in degrees; kernel 17), **Spline Mask** (closed Catmull-Rom curve through 3–8 points, coordinates 0…1; kernel 18, the inside by crossing number, the edge by distance to the curve) and **Invert Mask** (kernel 19). Also **Roto** (kernel 30, see [Roto and RotoPaint](#roto-and-rotopaint)), **Transform Mask** and **Dilate / Erode** (kernels 66–68). **Offset** (−250 … +250 px) is also available directly at Rectangle, Ellipse, Spline, Roto, Luma Key and Chroma Key: positive values widen the mask, negative ones shrink it, always by the real distance to the edge (round corners stay round). Shapes include it in their own distance function, which costs no pass. Keyers and any other masks get their distance field by jump flooding from edge pieces of subpixel accuracy (`Effects/Kernels/MaskOffset`). A mask widened like this acts wherever a picture or mask is connected: at the glow, at the alpha of a cutout material, at emissive and at pictures projected in 3D. All generators have feather (pixels, softly centered over the edge), antialiasing, invert and opacity and write `(m, m, m, m)`. A mask is an ordinary picture whose alpha is evaluated: so every picture can serve as a mask, and masks can be combined with Merge (In = intersection, Over = union, Out = difference) or blurred first. **Mask stream vs. effect-specific:** every normal effect has an optional mask input (*MaskMix*, kernel 16: the result of the effect where the mask is set, its input elsewhere). The glow also has its own alpha mask as a parameter. A bypassed mask generator at the mask input counts as "no mask".
- **Viewer, exact per frame:** MainWindow attaches a `VideoFrameProcessing` (`RenderCore/VideoFrameProcessing.h`) with the composition of *its* timeline frame to every shown descriptor. The frame is computed from the time stamp of the decoded frame (`timelineFrameOf`), not from the playhead. So a dissolve can no longer be off by a frame. The upload worker converts main and partner picture in the same submission and computes the composition with `VulkanEffectProcessor::recordComposition`. `VulkanVideoSettings::setWorkingEffects` remains as a global fallback for descriptors without processing (tests).
- **Stills** also go through the GPU: `VideoFrameDescriptor::fromImage()` packs them as RGBA (8 bit, 16 bit or float, depending on the source) into a descriptor (`PixelLayout::PackedRgba`), `video_convert.comp` unpacks them (format 3). Qt frames without a YUV layout (formerly a CPU fallback) take the same way.

### Lens flare

`stylize.lensflare` computes scene-linearly in 32-bit float what a lens makes of light: ghosts along the axis with color fringes and the shape of the iris, streaks, a diffraction star, a halo and lit dust (a picture of your own is possible at the input *Lens Dirt*).

- **Source of the light:** the brightest places of the picture above a threshold, a point (also led by a tracker) or the lights of a 3D scene at the input *Light & Camera*.
- **Output:** *Composite* or *Flare only*. On transparent ground the light gets as much coverage as it is bright.
- **Code:** `Effects/Kernels` (CPU reference) and `Shaders/Effects/lensflare.glsl`; checked in `lensflare_morph_tests`.

### VFX containers (VFX Subnet)

A **VFX Subnet** is a node with a graph of its own. **Ctrl+G** puts the chosen nodes into one, the picture stays the same; a double-click opens it, **◀ Clip Graph** leads back. Containers may lie in containers.

- **Ports:** *Subnet Input* and *Subnet Output* have no fixed number. A cable on the free **+** makes a port of its kind (picture, mask, scene, camera …) and names it; an unused one disappears.
- **Cost:** none. `EffectStack::flattened()` replaces the borders by the cables they stand for.
- **Bake:** the panel below the graph bakes all outputs with layers and deep samples in 32-bit float through the same store as the simulations (RAM, then SSD, `MemoryTierManager`). After that the graph in the container is no longer computed. States, *Auto-Rebake* and *Freeze* as under [Preview and bake](simulations.md#preview-and-bake).
- **Code:** `Effects/Stack/SubnetGraph`, `Simulation/ContainerBake`; checked in `vfx_container_bake_tests`.

### Effects per clip, free order, transitions

```text
              ┌──────────────────── per clip (CompositionLayer) ───────────────────┐
Main clip    ─ stage 0 ─ clip effects (VFX) ─ clip grade (Color page) ─ fades ─ fit into canvas ─┐
                                                                                                ├─ mix (share) ─ timeline effects ─ stage 1 ─ output
Partner clip ─ stage 0 ─ clip effects (VFX) ─ clip grade (Color page) ─ fades ─ fit into canvas ─┘
```

The grade sits **on the single clip**, not as a master grade over the finished composition: dissolve and timeline effects come afterwards, and in a dissolve each side has its own grade.

- **Clip effects:** `TimelineClip::effects` (`shared_ptr<const EffectStack>`, immutable; when split, both halves keep the same stack). Time is relative to the clip (`TimelineComposer::clipContext`): a Fade In as a clip effect starts at the start of the clip. Outside the clip (partner in a dissolve) the first or last state holds.
- **Color grade as a stage of its own per clip:** the Color page does not write into the effect graph but into `TimelineClip::grade` (`shared_ptr<const ColorGrade>`, `backend/Effects/Grading/ColorGrade`). The grade runs **on the clip** after its effects and before the fades (so a lift never raises the black of a fade), in the working space of the timeline settings (e.g. ACEScct, ARRI LogC, S-Log) and before the output transform (stage 1, LUT/display/target space). `FrameComposition` keeps one `CompositionLayer` per layer with the separate stages `effects` → `grade` → `fades`; viewer (`VulkanEffectProcessor::recordComposition`) and export (`VulkanExportRenderer`) run them at the same place as one ping-pong run, and so does the CPU reference (`composeReference`). The mathematics is that of `ColorCorrection` (kernel ColorOps), the same as in the node.
- **Fast path:** if the grade is off or neutral (`ColorGrade::isActive()`, that is `!isIdentity()`), `ColorGrade::chain()` returns an empty chain already when the composition is built (`TimelineComposer`): no extra pass, no intermediate picture. A neutral grade is not saved at all (`MainWindow::applyScopedGrade` sets `nullptr`).
- **Project file:** the grade stands per clip under `"grade"` (`{"values": [18 values], "enabled": bool}`; order as the parameters of `color.correction`, at the end lift, soft clip and clip level), only if it is not neutral. Older projects with 13 or 16 values are read with a neutral lift or without roll-off. When split, both halves keep the same grade.
- **Color Correction in the effects panel stays:** the node `color.correction` is still a normal effect in the graph and can be moved to any place; it is independent of the grade of the Color page. Older projects whose Color page had made such a node keep it as a node in the graph (it is not converted into the grade).
- **Transitions:** `TimelineClip::transition` (`TransitionKind`, `backend/Effects/Composition`) and `transitionFrames` at the incoming clip (old projects: `dissolveFrames` is read as a cross dissolve), for the clip that ends exactly at its start on the same track. The window lies centered on the cut (`start = cut − ⌊d/2⌋`) and is shortened to what both clips cover (`TimelineModel::maximumTransition`, `transitionWindow`). The share of the incoming clip is `(i + 1) / (d + 1)`, so never entirely one clip at the edge and exactly ½ at the cut with an odd d. `TimelineModel::layersAt(clips, frame)` returns main and partner clip with share, kind of transition and which side comes in; viewer and export use the same function. If the partner lies before the start of its source (or after its end), its edge frame is held.
- **Effects canvas:** with *Timeline resolution* (`TimelineSettings::effectsOnCanvas`) the clip effects reach over the whole timeline format, see [Limits](#limits-of-glow-merge-masks-keying-and-auto-snap). `TimelineComposer::Format` carries rate, timeline size and the shape of the source pictures (`PictureShape`: raster and pixel aspect ratio); `EffectContext::pixelScale` converts px values to the output size.
- **Canvas:** every layer comes onto the canvas in exactly one pass: without a transform in the kernel *Fit*, otherwise in *MediaTransform* with one matrix for fitting and transform, see [Data window and display window](#data-window-and-display-window). After that the transition runs premultiplied in the kernel *Mix* (parameters: weight, kind, progress, incoming side; Cross Dissolve mixes, Dip to Black/White fades to the color in the first half and to the new clip in the second, Wipe moves a vertical edge from left to right, Slide moves the new clip from the right over the old, Push moves both to the left; CPU reference `FrameComposition::mixReference`), then the timeline effects follow. The canvas is the output size in the export and the timeline format in the viewer. If a clip on its own already has that shape, the pass is dropped.
- **Handling, rules, Inspector:** see [Timeline, left panel and transitions](timeline.md#timeline-left-panel-and-transitions).
- **Fades:** a fade is bound to the clip (when split, the Fade In stays left, the Fade Out moves right) and is converted when the frame rate changes.
- **No fixed limits any more:** `EffectChain` accepts any number of passes and parameters. `VulkanEffectProcessor::Frame` is a growing arena: descriptor pools of 64 sets and parameter buffers of 16,384 floats are added when needed, and `reset()` frees them after the fence. Large blur: up to σ = 20 it is computed exactly. Above that comes a prefilter with σ = step, then two passes with taps at a distance of `step = ⌈σ/20⌉`. The variances add up to the wanted σ. There are at most 256 taps per side and pass; a larger radius only raises the step (protection from GPU timeouts, nothing is dropped).
- **Accuracy:** `vulkan_export_tests` checks every effect of the catalog (default and strong values) and a whole stack against the CPU reference: deviation ≤ 5·10⁻⁷, with very strong color correction (contrast × power ≈ 9) relatively ≤ 4.2·10⁻⁴ (`log2`/`exp2` of the GPU).

### Keyframes, masks in the viewer and media in the graph

**Keyframes (`backend/Effects/Stack/EffectKeyframes`)**

- **Time base:** a key lies on a whole frame of the timeline rate (`FrameRate {num, den}`), counted in source frames of the clip: `source start (in point) + frame in the clip` (`EffectContext::sourceFrame`, set by `TimelineComposer::clipContext`). There are no milliseconds and no rounding. After a cut the animation runs on seamlessly in both halves, because both show the same source frames.
- **Data:** a `KeyframeTrack` (sorted `Keyframe{frame, value, interpolation}`) per animated value, an `EffectAnimation` (value index → track) per node (`EffectInstance::animation`). `valuesAt(frame)` returns the values of a frame; before the first and after the last key its value holds.
- **Interpolation:** `linear` (default), `hold` (step), `ease` (smoothstep) and `bezier` with tangents per key: Auto (without overshoot), Linear, Flat, Aligned, Broken. The slope is stored in value per frame; it is in the file only for tangents other than Auto.
- **Evaluation:** the graph compiler builds every node with `valuesAt(sourceFrame)`. Viewer (GPU and CPU) and export read the same `EffectChain`, so the same values per frame. An animated graph counts as time-dependent and is built anew for every frame.
- **Saving:** in the node JSON under `"animation": [{"value": i, "keys": [[frame, value, "linear"], ...]}]`. Projects without keys stay unchanged.
- **Change of rate:** when the timeline rate changes, `TimelineWidget::setFrameRate` converts the keys (and the offset of the media nodes) of all clips through `EffectStack::rescaled(old, new)` to the new frame grid, with the same rounding as for clips (`FrameRate::rescaleFrames`).
- **Handling (Effects page):**
  - **◆/◇ beside every number and color control:** sets a key at the playhead or deletes it. A color keys its three channels R, G, B together (if one of them has a key there, the click deletes all three); every channel interpolates for itself. Orange means: the value is animated. When the last key is deleted, the value shown stays as a fixed value.
  - **◀ Key / Key ▶** in the head of the parameters: jumps to the previous or next key of the node (the playhead moves).
  - **Auto-Key:** if a value is animated and there is no key at the playhead, a change (control or dragging in the viewer) is refused without Auto-Key, with a note. With Auto-Key a new key arises there. If a key is already at the playhead, it is always updated directly. Values that are not animated change for the whole clip as before.

**Key timeline (`App/Effects/KeyframeStrip`)**

- Sits at the bottom of the Effects page over the whole width, directly below node graph and parameters. There is no other timeline on this page; this is the time line of the page.
- **Scale:** the full width is exactly the edited clip: from its source start over its length in frames (timeline rate). Every frame is a cell of equal width, the ruler is labeled with source frames (steps 1, 2, 5, 10, 20, 50 … depending on the width). Another or a trimmed clip adapts the scale at once.
- **White ticks:** at every frame where the **chosen node** has a key (`EffectAnimation::keyFrames()`, all animated values together). Another node, a new or deleted key and Auto-Key changes appear at once. Without keys or a selection there are no ticks.
- **Playhead:** a red line at the source frame under the playhead. A click or drag in the strip moves the playhead inside the clip.

**Masks in the viewer (`App/Viewer/MaskOverlay`, `ViewerOverlay`)**

- If a Rectangle, Ellipse or Spline Mask node is chosen on the Effects page, the viewer shows its handles. That holds only when the edited clip is the picture in the viewer (topmost clip at the playhead) and only in viewports with **Follow Current Frame**. Viewports with **Hold** show an older picture and no handles, detached ones neither.
- **Dragging:**
  - **Area:** moves the shape.
  - **Corners and edges:** scale, the opposite side stays. With `Alt` it scales around the center.
  - **Handle above the shape:** rotates, with `Shift` in steps of 15°.
  - **Spline:** drag points singly; the area moves all points.
- **Two-way sync:** every drag goes through `EffectsPanel::editValues`, so through the same keyframe rules as the controls (Auto-Key, refusal). Controls, clip and viewer update live. The other way round every change of a control, every seek and every key jump moves the handles at once.
- **Conversion viewport ↔ picture (`backend/ImageRendering/ViewerTransform`):** `ViewerMapping` uses the same fitting computation as the display pass of the GPU (`fitRect`, integers as in the shader), plus zoom, pan and the device pixel ratio. Mask coordinates (0…1 relative to the clip picture, y down, rotation in pixel space) therefore land on the picture with pixel accuracy.
- **Zoom and pan:** the same in every 2D viewer (Edit, Color, Effects, Node Viewer, source monitor, further viewports). The wheel zooms around the point under the pointer (factor 1.25 per notch, 0.1× to 16×), the held middle mouse button moves the picture. Back to "fit": double-click with the middle button, **H** (the viewer under the pointer, otherwise the one with the focus; can be changed in the shortcuts) or **Shift+Z** in the clicked viewer. Only the display pass changes, no picture is decoded or computed again: a move costs the GUI thread 0.02 ms. The viewer redraws handles once per turn of the event loop (1.1 ms at 2560 × 1368).

**Media from the media bin into the graph (`composite.media`)**

- Drag an image or video from the media bin into the node graph. A **Media** node arises with the media id (path) of the bin entry, without a copy and without a new timeline clip. It has no input, delivers a picture and can hang on a **Merge**, for example, as foreground or background. The graph refuses audio. The node is not in the library, it only arises by a drop.
- **Parameters:** fit (Fit, Fill, Stretch, Original size; the same fitting mathematics as the Fit kernel) and offset in frames.
- **No flicker below titles:** `App/Viewer/LayerPrefetch` opens the decoders of the layers before their clip or the title above it begins. If a picture is missing during playback all the same, the last complete one stays for at most 300 ms (`FrameHold`) instead of the layer disappearing briefly.
- **Pipeline:** there is no decoder path of its own. Images come from the media registry, videos from `PartnerFrameSource` decoders (`App/Viewer/MediaFrameSources`, one per layer, at most 16). Everything goes through the same GPU upload and the same OCIO stage (input → working space) as clips and lands as a float picture with alpha in the working space. Outside the fitted picture and as long as a frame is missing the node is transparent. The export uses the same requests (`EffectChain::media()`) and decodes them frame-accurately.
- **Time:** the video frame for the source frame of the clip (plus offset) is found with `mapToSourceFrame` and the chosen rule for differing rates (`TimelineComposer::mediaFrame`), as for clips. So the node runs in sync with the timeline.
- **No sound:** media nodes make no audio track, no audio link and no mixer entry. Their decoders have no audio output; that also holds for the partner decoders of transitions.
- **Limits:** media nodes act only in clip graphs. The CPU viewer without Vulkan does not show them, it computes them as transparent; the export on the CPU does show them.

### Background, merge tool and math falloff

**Combining media and Background with the clip (merge tool)**

- **Why an image or video used not to go to the merge cleanly:** the Media node itself computed correctly, the problem was in connecting. In the clip graph the clip (Media In → … → Merge) usually occupies the **Background** of the merge already. A cable of the media node dropped onto the body of the merge snaps, by the auto-snap rule, into the free **Foreground**. So the picture lay *over* the clip and hid it. It only came behind when the ports were rewired by hand. Without a merge on the way to Media Out the media node was not computed at all (dashed).
- **Tool:** right-click on a node in the graph (`EffectNodeGraph::NodeAction`, `EffectStack::composite` / `swapInputs`):
  - **Merge over the clip:** a new merge goes before Media Out. The node becomes foreground, the former output picture (the clip with its effects) background.
  - **Merge behind the clip:** the same the other way round. The node becomes background, the clip lies above; it is visible where the clip is transparent or a mask input at the merge limits it.
  - **Swap Background / Foreground:** exchanges the two picture inputs of a merge.
  The commands hold for every node with a picture output (Media, Background, effects). For curves and for the node that already feeds Media Out directly they are off.

**Background (`composite.background`)**

- A generator without an input: a constant color with opacity in the size of the clip picture (kernel `Fill`, 21). The color is unlimited in the float working space, color and opacity can be animated with keyframes. Typical use: in the background of a merge (or by "Merge behind the clip") behind a clip with alpha, a media node or a masked layer.

**Math (Falloff) (`mask.math`): roll-off as a mathematical function**

- A node with a **curve output** (green) instead of a picture. It connects only to the **Falloff** port of masks (Rectangle, Ellipse, Bézier, Spline) and of the **Glow**; it can also drive any number through ƒ. A curve cable never goes into a picture or mask port, a picture never into a falloff port (`EffectStack::canConnect`).
- **What is computed:** across the feather of the mask `t` runs linearly from 0 (outer edge of the feather) to 1 (inner edge); without feather t is a step 0/1. The value of the mask is exactly **f(t)** of the math node, times opacity, inverted 1 − f(t). Without a connected, active math node the usual soft transition (smoothstep) stays. f(t) is a mathematical value, no lookup in a table: CPU reference, GPU kernel and plot compute the same program (`MathCurve`).
- **Functions, each with controls of its own** (the others are hidden):

  | Function | Formula | Controls |
  |---|---|---|
  | Linear | f(x) = m·x + b | Slope m, Intercept b |
  | Quadratic | f(x) = a·x² + b·x + c | a, b, c |
  | Exponential growth | f(x) = N0·e^(r·x) | Start N0, Rate r |
  | Logistic growth | f(x) = L / (1 + e^(−k·(x − x0))) | Maximum L, Steepness k, Midpoint x0 |
  | Custom | your own expression in x | expression, plus a, b, c |

- **Normalize 0…1** (on by default) maps f affinely so that f(0) = 0 and f(1) = 1, that is (f(x) − f(0)) / (f(1) − f(0)): outside the mask is 0, inside 1, between them it has exactly the shape of the function. Off means: the raw value of the function. At mask inputs it is limited to 0…1.
- **Custom expressions:** `x`, the controls `a`, `b`, `c`, the constants `pi` and `e`, the operators `+ - * / ^` (`^` right-associative and stronger than the sign: `-x^2` = −(x²)), implicit multiplication (`2x`, `3(x + 1)`), numbers such as `1.5e-2` and the functions `exp, ln (log), sqrt, abs, sin, cos, tan, floor, min, max, pow, clamp`. Examples: ease-out `1 - (1 - x)^3`, gamma `x^a`, sine roll-off `sin(pi x / 2)`. Undefined gives 0 (ln of x ≤ 0, root of a negative, negative base with a fractional exponent, 0/0); values are limited to ±10³⁰, `exp` computes at most e⁶⁹. At most 128 program values and 16 nested terms (GPU stack). A faulty expression shows its message in the plot, the mask then falls back to smoothstep.
- **Display (`CurvePlot`):** below the parameters the function stands on a linear scale: x from 0 to 1 with ticks at 0.25, y with steps of 1, 2 or 5·10ⁿ. The y range always contains 0 and 1 and grows with the curve. The range 0…1 that a mask uses is shaded. Above it stands the formula with the current numbers (or the error). Plot and mask follow keyframes and controls at once.
- **Animation:** all controls of the math node can be keyed. The curve is evaluated anew per frame, for example a growing steepness for a roll-off that gets harder. The expression itself is text and holds for the whole clip.

### Expressions, Pixel Math, curve editor and undo

**Expressions and linked values (`ParameterLinks`)**

- **ƒ** beside every number control opens the dialog. An expression computes with `value` (the value with keyframes), `frame` (source frame), `time` (seconds), `width` and `height`: `value + 10*sin(2 pi time)`. A chosen math node gets the result and returns f(result). Switch *Normalize* off for that, otherwise it maps to 0…1.
- Evaluated in one place: `EffectStack::valuesOf()` (keyframes → link → limits of the parameter). `setLink` refuses loops. JSON at the node: `"links": [{"value", "expression", "node"}]`.

**Pixel Math (`composite.math`, kernel 25)**

- Inputs A, B (optional) and Mask, eight fixed operations and a formula of your own. Names: `a`, `b` (this channel), `ar ag ab aa`, `br bg bb ba`, `x`, `y` (0…1), `k1`–`k3`, `frame`, `time`, `width`, `height`. It is the same program machine as the math node (`MathCurve`), run per pixel on the GPU.

**Curve editor (`KeyframeCurvePanel`)**

- **Curves** in the head of the parameters shows it above the key timeline; both share the same time axis (`FrameAxis`). Drag keys (Shift: only the value), drag tangents (Alt breaks them), double-click sets a key, right-click chooses interpolation (Linear, Step, Ease, Bézier) and tangents (Auto, Linear, Flat, Aligned, Broken).

**Undo / redo**

- Changes of the graph stand in the same history as the cuts (see [Editing and navigation](timeline.md#editing-and-navigation)). Graphs are immutable, so a step holds only pointers. Changes of the same kind within 0.7 s (a drag of a control) are one step.

### Node search, keying and premultiplication

**Node search (`Tab`, `NodeSearch` + `NodeSearchPopup`)**

- **Tab** opens a search field at the pointer in the node graph (and in the viewer of the Effects page). It searches name, category, tags and short forms (`mrg` = Merge, `ibk` = Image-Based Keyer), also with gaps between letters (`gsn` = Gaussian Blur). Order: exact short form and start of name, start of word, tags, category, loose letters; nodes used often rise within their level.
- The first hit is chosen. **Enter** puts the node at the cursor and closes the field, the arrow keys choose, Esc cancels.
- **Wired automatically:** the output of the chosen node goes into the main input of the new one (for Merge into the background). Placing and cable are one undo step.
- A key press costs about 3 µs. The usage counters are in the user settings (`effects/nodeUsage`).

**Search in the library (`NodeLibraryPanel`)**

- The field above the library filters the tree while you type, with the same search as Tab. Letters hit are marked; if only a search word fits (e.g. `greenscreen`), it stands beside the name.
- Below stand the number of hits and the node that **Enter** adds. ↑ / ↓ choose another, **Esc** or × shows everything again, folded as before. Without a hit field and row turn yellow.

**The keying nodes (category Keying)**

| Node | Task |
|---|---|
| **Image-Based Keyer** (`key.ibk`) | Compares every pixel with the screen color *at this place* (clean plate) instead of a fixed color. The port **Clean Plate** takes a filmed or generated plate; if it is open the keyer generates it itself |
| **Clean Plate** (`key.plate`) | The empty screen from the picture: detect the foreground, take off the edge of the screen (*Erode Screen*), fill the holes through a pyramid. *Covered Screen from: Neighboring frames* fetches hidden places from the neighboring pictures, *Grain* gives filled areas the noise of the screen |
| **Matte Refine** (`key.refine`) | Guided filter with RGB guidance: the matte follows the edges of the picture. *Trimap* changes only the band around the edge |
| **Color Unmix** (`key.unmix`) | Solves C = α·F + (1 − α)·B for F: *Closed form*, *Extrapolate* (color of the nearest covering foreground) or *Combined* |
| **Despill** (`key.despill`) | Average, Maximum, Limit to Red / Green / Blue, Hue shift. *Keep Luminance* = 1 keeps the luminance |
| **Additive Keyer** (`key.additive`) | Transfers what the screen shows to the new background: brighter details by plus, shadows by multiply. For hair, smoke, blur |
| **Edge Extend** (`key.edge`) | Pulls the color of the covering foreground outwards over the edge, the matte stays |
| **Luma Keyer, Chroma Keyer** (`mask.luma`, `mask.chroma`) | Masks from brightness or hue (former mask nodes, ids unchanged) |
| **AI Core Matte** (`key.ai`) | Matte from a segmentation network, see below |

- **Matte inputs:** IBK, Luma, Chroma and AI Core Matte have three yellow ports each. **Core** makes opaque, **Holdout** punches out, **Garbage** throws away, in this order; so Garbage always wins.
- **Usual way:** Clean Plate → IBK (Core from AI Core Matte or a roto shape) → Matte Refine → Color Unmix → Despill → Merge over the background.

**AI Core Matte: models**

- **Usable at once:** if *Model* stays empty, the **MODNet** that comes with the program computes (portraits, 13 MB, Apache 2.0, `resources/models`). *Input Values* holds only for models of your own.
- **Your own model:** an ncnn file `.param`, the weights (`.bin`, same name) lie beside it. Convert ONNX models with `pnnx` first and check the license.
- **The node recognizes the inputs from the `.param` file** (`MatteNetwork`):

| Network | Inputs | From |
|---|---|---|
| Single picture (MODNet, PP-Matting) | picture | footage |
| With trimap | picture and trimap, as a second tensor or as 4th channel | port **Trimap** (0 = background, 0.5 = unknown, 1 = foreground). If it is open: Core = foreground, Garbage = background, the rest unknown |
| Temporal (Robust Video Matting) | picture and four states r1–r4 | remembered per node and given to the next picture; after a jump they start at zero |

- **Output:** an alpha map with one channel, or two (background / foreground). Networks with other inputs are refused, naming them.

**Playback of AI mattes and temporal plates (`FrameAnalyses`)**

- Both compute in threads of their own. The interface never waits.
- **Start of the engine:** if the network loads for longer than 0.7 s (some seconds the very first time), "Initializing AI engine…" stands above the picture, in the export in the status bar.
- **Ahead:** the current picture first, then the next eight. What is finished lies in a cache (at most 96 MB per kind).
- **Not finished yet:** the nearest finished matte of the same clip appears (at most 24 pictures away), otherwise transparency. The unkeyed picture never appears. Until then a clean plate fills only from its own picture.
- **View → Wait for AI Matte during Playback:** picture, sound and clock stop until the current and the next pictures are finished.
- **Export:** computes every picture exactly. If the model is missing or the network fails, it stops with the reason instead of writing unkeyed pictures.

**Clean plate from neighboring pictures (`TemporalPlate`)**

- At most eight pictures from ± *Range*. One homography per picture removes the camera motion; pictures whose screen does not fit afterwards (cut, change of light) are dropped.
- Per pixel the mean of the cleanest screen colors counts. What no picture shows, the pyramid fills.
- In the test film the error behind a walking figure drops from 0.074 to below 0.001 (fixed camera).

**Premultiplication (`AlphaState`)**

- All nodes compute with straight alpha. **Premultiply** and **Unpremultiply** (Composite) change it explicitly.
- **Source:** *Alpha Mode* at Media In (click on the node) and at every media node: **Auto**, **Premultiplied**, **Straight**. Auto takes what the file says: codec data (FFmpeg `alpha_mode`) and the graphics mode in the QuickTime header; PNG is straight by specification, the reader converts EXR when loading. If the file says nothing, straight holds.
- `alphaModeAt()` derives the state of every output from source and graph without reading a pixel. The Node Viewer shows it as the row *Alpha*.
- **Warning** in the viewer, below the graph and in the Node Viewer if something is multiplied twice, divided twice or a premultiplied picture is led into a node that expects straight alpha. The first wrong place is named.

**Measured** (UHD, RGBA32F, GPU timestamps, RTX 5080; `vulkan_keying_tests`):

| Node | Passes | Time |
|---|---|---|
| Clean Plate / with *Grain* | 44 / 46 | 1.8 / 2.3 ms |
| Image-Based Keyer with a generated plate | 46 | 2.3 ms |
| Matte Refine, 12 px / 256 px | 12 / 16 | 2.4 / 10 ms |
| Color Unmix | 69 | 3.6 ms |
| Despill | 1 | 0.7 ms |
| Edge Extend | 21 | 1.8 ms |
| Complete key (10 nodes) | 107 | 8.9 ms |

In the background, per picture: MODNet at 512 px 7–13 ms, temporal plate from 1080p ProRes 19 ms (with decoding). Queueing the next eight pictures costs the interface 0.4 ms.

### Selection and navigation in the node graph

**Selection frame and groups (`EffectNodeGraph`)**

- **Drawing it:** pressing on an empty place and dragging draws a dashed selection rectangle. Every node and pool (Media In/Out) whose body the rectangle touches is marked, live while dragging. The mouse position is converted to graph coordinates through the view transformation (`viewportTransform`, with zoom and pan); the test "touched" runs in graph coordinates against the body of the node (without the port margins).
- **Extending:** with Shift or Ctrl the frame adds to the selection; Shift/Ctrl-click on a node takes it into the group or out of it. A click into the void (a frame without a hit) clears the selection.
- **Moving together:** whoever drags a marked node drags the whole group by the same offset. Cables stay connected and follow; only the positions change, and they are saved once per drag (`Handlers::moved` gets all moved nodes together). A click into the group without dragging chooses only this node.
- **Parameters and deleting:** the first marked effect node shows its parameters. Del deletes all marked nodes; pools stay.
- **What stays as it was:** ports (dragging cables), the bypass dot, cables (clicking) and the context menu; the frame starts only on empty ground.

**Pan and zoom**

- **Pan:** with the wheel held down (middle button) the area follows the mouse. On release, on losing the focus (another window) and when the button is no longer held at the next mouse event (released outside), panning ends cleanly and the cursor is reset. The nodes themselves do not move.
- **Zoom:** the wheel zooms continuously around the cursor: the point of the graph under it stays. One notch changes the zoom by about 20 %, touchpads (pixel deltas) zoom finely. Limits: 20 % to 300 % (`EffectNodeGraph::MinZoom`, `MaxZoom`).
- **Area:** the working area is fixed and large (±100,000), there are no scroll bars any more; pan and zoom replace them. A new clip is fitted (`frameAll`: everything visible, at most 100 %); while editing the same graph the view stays.

**Shortcuts (Edit → Settings → Keyboard Shortcuts)**

| Action (id) | Default |
|---|---|
| Node Graph: node search (`nodeSearch`) | Tab |
| Node Graph: Select All Nodes (`graphSelectAll`) | Ctrl+A |
| Node Graph: Clear Selection (`graphClearSelection`) | Ctrl+Shift+A |
| Node Graph: Zoom In / Zoom Out (`graphZoomIn`, `graphZoomOut`) | Ctrl++ / Ctrl+- |
| Node Graph: Zoom 100 % (`graphZoomReset`) | Ctrl+0 |
| Node Graph: Frame All Nodes (`graphFrameAll`) | F |
| Node Graph: Pan Left / Right / Up / Down (`graphPanLeft` …) | Alt+arrow keys |

- They act only while the node graph is visible (Effects page); a text field with the focus keeps its own shortcuts (e.g. Ctrl+A).
- Like all actions they can be changed freely in the settings and are saved in the user file; after a restart your own keys hold.
- **No collisions:** if a user has already given the default key of a new action to another one (e.g. `F` to the cut tool), the new action gets no key and is registered unassigned with a note in the log (`ShortcutManager::bind`). Existing assignments are never overwritten; the dialog refuses duplicates when saving.

### The yellow mask port

Every mask input (effects, Merge, Invert Mask, Garbage / Holdout / Core of the keyers, Analysis Mask of the trackers, Camera Tracker (3D)) is yellow, as are the outputs of the mask nodes and their cables; a dragged cable already has the color of its stream (`EffectNodeGraph::portColour`). The port itself says what it takes:

- **Tooltip** above every port (`EffectCatalog::portHint` / `outputHint`, generated from the catalog, so a new mask node is in it by itself): for the mask port the mask nodes (Rectangle, Ellipse, Bézier, Spline, Transform Mask, Matte Choker, Invert Mask), Luma and Chroma Keyer and every picture through its alpha (Media In, media nodes, every effect, Merge, Render 3D), plus the formats with alpha: ProRes 4444 and FFV1 with alpha, stills with alpha (PNG, TIFF, EXR), Render 3D with a transparent background. Other sources are opaque and mask nothing. Refused: curves, motion, 3D scenes, camera tracks.
- **While dragging** a cable, all ports that would accept it get a ring in their color; the others fade (`EffectNodeGraph::portState`). The same rule decides as on letting go (`EffectStack::canConnect`): a wrong cable is still refused cleanly.
- The **pink track port** of Camera 3D is unchanged: it takes only the output of a Camera Tracker (3D) or Object Tracker (3D), as does the input *3D Track* of Simulation Subnet, ParticleEmitter, VolumeSource, Mesh, Text, Light and Card.

### Data window and display window

As in OpenEXR and Nuke every layer has a **data window**, the native raster of its file with its pixel aspect ratio (PAR), and all share a **display window**, the format of the timeline (the output size in the export). Effects, grade and fades compute in the data window. Only the last step of a layer puts it on the canvas, and only there the picture ends.

```
File (6000 × 4000, PAR) → effects → grade → fades → crop/opacity ──► canvas 1920 × 1080 → blend → transition → timeline effects
         └────────────────── data window ─────────────────┘   └ one pass: P_source = M_fit⁻¹ · M_clip⁻¹ · P_canvas
```

- **One matrix:** `PictureWindow::sourceMatrix` (`backend/Geometry/PictureWindow.h`) combines scaling mode, PAR, position, scale, rotation and anchor, computed in `double`. Kernel 29 (*MediaTransform*) and the CPU reference read straight from the native picture with it. There is no intermediate picture between fitting and transform, so no crop and no second filter either.
- **Cost:** one dispatch per layer, whether only fitted or also moved; none if a clip already has the shape of the timeline. Measured (RTX 5080, 6000 × 4000 in HD, with upload, varying by run): 8.2–8.5 ms fitted, 8.8 ms moved, rotated and scaled. The 0.3–0.6 ms are the filter that averages the texels of the file under each output pixel; first fitting and then moving would be 8.3–8.7 ms, but filtered twice and cropped at the edge of the canvas.
- **One track like many:** the topmost clip, the clips below it and the partner of a transition run through the same function (`CompositionProgram`).
- **PAR:** comes from container or codec (`DecodedPicture::pixelAspect`), is reversed when turned by 90° and is also in new proxies. The Inspector names it if it is not 1. Source views without a timeline show square pixels.
- **Bars are canvas:** beside a 4:3 or 9:16 clip the track below is visible, even if the clip is not moved.
- **Culling:** a clip is dropped only when the whole transformed picture of the file lies beside the canvas (`LayerLook::isHidden`).
- **Handles:** mask and tracker points in the viewer use the same mapping (`VideoFrameProcessing::clipRaster`, `ViewerMapping::ofRaster`), so they sit right on a rotated clip too.

### Limits of glow, merge, masks, keying and auto-snap

What the tools of the node graph deliberately **cannot** do or where they behave differently from what you might expect. Everything refers to the current state of the code (`EffectStack`, `EffectChain`, `Kernels/`, `working_effects.comp`, `EffectNodeGraph`).

**General (all nodes)**

- **Only inside one clip.** A graph belongs to exactly one video clip. Its picture sources are **Media In** (this clip), **Media** nodes from the media bin, **Background** and Render 3D. A merge cannot mix in another timeline clip or track directly; dissolves between clips run through the transitions.
- **What can be animated.** Numbers and colors by keyframe (linear, hold, ease, Bézier with tangents), numbers also by expression or math node. Choices (e.g. mode) and texts hold for the whole clip. The shapes of **Roto** have keys of their own (see [Roto and RotoPaint](#roto-and-rotopaint)).
- **Tangents have a fixed length.** The handles of a Bézier key always reach a third of the way to the neighboring key; the slope can be set, not the weight. That way the evaluation needs no root finding.
- **Expressions compute with themselves and the frame.** Known are `value`, `frame`, `time`, `width`, `height`. They do not reach the values of other nodes, only through a linked math node. Colors have no expression in the interface. An invalid expression leaves the value unchanged. The control always shows `value`, not the result.
- **Pixel values depend on the effects canvas** (Edit → Settings → Timeline).
  - *Clip picture* (default, also for older projects): px are pixels of the source. The same radius acts half as strongly at 4K as at 1080p, masks end at the clip picture.
  - *Timeline resolution*: effects compute on picture and timeline format together, the picture lies in it uncropped. Masks reach the letterbox, px are timeline pixels, independent of the output size. The raster is never coarser than the source: nothing loses sharpness, but a 6K source costs the computing time and memory of 6K here too. **Trackers** go on measuring in the clip picture; with an aspect ratio other than that of the timeline their motion does not fit then.
- **Relative coordinates.** Center, size and points of the masks (0…1) refer to this picture (clip or canvas). Width = height gives a circle or square only with a square picture.
- **Limits of undo:** at most 200 steps. The history starts anew when a project is opened, the timeline rate changes or a used file is removed from the media bin. Tracks with lock, mute and solo belong to it, target tracks and project settings do not.
- **Caching.** A node that feeds several inputs is computed once per frame and kept in GPU memory until the last reader is done. Across frames only **static masks** stay (from the second equal frame, at most 256 MB). Static picture nodes are computed anew per frame. The CPU reference keeps no masks.
- **Memory.** Every merge and mask input needs an extra intermediate picture in float precision for the duration of the frame. When VRAM gets short, the graph computes in [tiles](playback.md#large-pictures-in-tiles).
- **Precision in the viewer.** *View → Viewer Precision*: Automatic follows the bit depth of the timeline (8 bit computes effects in RGBA16F), or fixed RGBA16F or RGBA32F. In 16F values above 65504 saturate, small deviations (about 3 decimals) are possible. The export always computes in RGBA32F. The choice holds until you quit and is not saved.
- **Bypass passes the main input through.** For a merge that is the background. A bypassed mask generator at a mask input means "no mask", in the picture path it delivers the Media In picture.
- **Open required inputs.** Media Out then shows a transparent picture (see [Media Out: deterministic](#media-out-deterministic)). An open mask input is ignored silently.

**Glow (`stylize.glow`)**

- **Two kinds of spreading.** *Multi-level* (new, default) is a pyramid of halvings, at most 12 levels. *Single Gaussian* is the former single blur; projects from before keep it together with the edge "Edge pixels".
- **Graininess of the pyramid.** The glow is centered on its source, but its brightness varies by a few percent with the place in the pixel grid (test: at most 5 %). Very small moving lights can pulse slightly; *Single Gaussian* does not.
- **Falloff port (math node).** The curve f(t) weights the levels from far (t = 0) to near (t = 1) and so acts only with *Multi-level*; as *Threshold knee* it shapes the transition at the threshold in both kinds. Negative values of the curve count as 0.
- **Anamorphic and color fringe.** Aspect stretches the glow only horizontally or vertically, not diagonally. Chromatic Aberration shifts red and blue radially to the center of the picture. The glow has no streaks or lens reflections; Lens Flare makes those.
- **Edge.** *Multi-level* computes with black outside the picture. There is no light from outside, the glow gets darker towards the edge.
- **Ranges:** Threshold 0–20, Radius at most 1000 px, Intensity at most 10, Tint at most 4 per channel. Negative values do not glow.
- **Transparent areas.** The glow also puts light over transparent areas and raises the alpha there (at most 1).
- **Mask before or after the glow.** *After* limits the result; light from outside shines into the mask. *Before* masks the light before spreading; the glow then runs beyond the edge of the mask. Both at once need two nodes.

**Merge (`composite.merge`)**

- **Several foregrounds share the settings.** For layers with different modes or transforms chain several merges.
- **Transform of the foreground.** Position (in picture heights), rotation and scale chain with a transform before them and with the tracker into one single sampling. The pivot is the center of the picture.
- **Cropping.** Every intermediate picture has the size of the picture. If the transform or merge hangs directly on a **Media** node, that is sampled uncropped, also outside the picture. After any other node the content outside the picture is lost.
- **Channels.** Channels switched off keep the background. Without the alpha channel a merge does not change the coverage.
- **Premultiplied or not.** *Premultiplied* (default) uses the W3C form for the separable modes; where only one layer covers, it stays unchanged. *Unpremultiplied* computes the formula on the pure colors and lays the result in by coverage.
- **Color at alpha 0** is kept (*Keep background*); older projects go on writing black there.
- **Divide by 0** gives 0. Overlay, Soft Light and Hard Light are meant for 0…1; values above go on computing without a limit and can surprise.
- **No clipping.** Results above 1 and below 0 are kept. Mix and mask lie in 0…1.

**Pixel Math (`composite.math`)**

- **One formula for all chosen channels.** `a` and `b` are the channel in question. It computes on the straight (not premultiplied) colors, unlimited. Alpha is off by default; an open B counts as 0.
- **Only this pixel.** There are no neighboring pixels, loops or conditions. At most 128 program values and 16 nested terms. An invalid formula shows its message below the parameters, picture A runs through unchanged.

**Masks (category Mask)**

- **Rectangle and Ellipse.** No rounded corners. Center −0.5…1.5, width and height at most 2 (relative to the picture), rotation ±180°.
- **Feather is centered on the edge,** at the edge the value is 0.5. For Ellipse and Bézier it follows the real distance to the edge and is equally wide all around. A small shape with a large feather never reaches the full value in the middle.
- **Antialiasing** is on for new masks: at feather 0 the edge is one pixel soft. Older projects keep hard edges and the former approximate distance of the ellipse; both can be changed at the node.
- **Roto.** Any number of shapes and points. The curve is broken into segments with an accuracy of 0.1 px; the effort grows with their number. Shapes combine in their order (Add, Subtract, Intersect), they cannot be reordered. Opacity and stroke width hold for the whole node, the feather of the node and that of a point add up. If a shape crosses itself, holes arise (even-odd rule).
- **Spline Mask** stays for old projects: 3–8 points, closed, Catmull-Rom with 8 pieces per section. In return its points can be keyed.
- **Transform Mask.** Offset in pixels and in shares of the picture, rotation, scale around the center of the picture. Outside, the mask is 0; a part cut off by the edge of the picture does not come back.
- **Luma and Chroma Keyer** are now under Keying, see below.
- **Mask Offset.** For arbitrary masks the edge is where the alpha crosses 0.5; a soft gradient becomes an edge with *Softness*. Measured in 3840 × 2160 on the RTX 5080: 0.37 ms at 5 px, 0.51 ms at 30 px, 0.63 ms at 250 px. The offset of the shapes costs nothing extra. At very sharp corners the field deviates by up to 1 px.
- **Mask values.** Masks are pictures `(m, m, m, m)`. At every mask input only the alpha counts, limited to 0…1.
- **Mask before the effect** (*Mask Stage: Before*) exists for Gaussian Blur and Glow. All other effects blend their finished result against the input. *Before* at the blur softens only the masked part and lays it over the original.

**Keying (category Keying)**

- **Clean plate behind hair.** The plate does not recognize half-transparent places reliably as foreground. In the test picture the mean error is 0.001, single pixels behind fine hair deviate by up to 0.18. Adjust *Threshold* and *Erode Screen* or connect a filmed plate.
- **Color Unmix** cannot compute a color back from almost transparent pixels; *Combined* takes that of the nearest covering foreground there, at most *Reach* px away.
- **Matte Refine** follows only edges visible in the picture. If foreground and background have the same color, it blurs the matte. Large radii cost more.
- **Additive Keyer** needs an opaque background. It makes no alpha and belongs at the end of the key.
- **Despill** also changes real colors of the foreground that resemble the screen color; a mask at the mask input limits it.
- **Luma and Chroma Keyer** smooth no noise; dark, colorless pixels have no reliable hue.
- **Clean plate from neighboring pictures** computes with 540 lines and reads the footage itself; it does not see effects before it. A homography does not make up for moving folds, parallax and shadows. Places hidden half-transparently in every picture stay discolored.
- **Places hidden for good:** what no picture shows the node can only guess. Then drag a clean reference picture (the empty screen in the same framing, still or video) from the media bin into the graph and connect it to the input **Clean Plate** of Image-Based Keyer, Color Unmix or Additive Keyer. A still only fits a fixed camera. The note is also at the node and in the tooltip of the input.
- **Grain** transfers the noise from free screen areas of the same picture, not from a camera profile.
- **AI Core Matte** reads the footage itself (clip or media file, like a tracker): the network does not see effects before it, log material reaches it unchanged. Core, Garbage and Trimap get to the network only if they arise solely from this footage or from masks.
- **MODNet** is made for people and computes every picture on its own, the matte can flicker.
- **Robust Video Matting** runs (tested with `rvm_mobilenetv3`), but because of the GPL-3 it does not come with the program. The state depends on the starting picture: after a jump the first mattes differ from continuous playback.
- **ViTMatte does not load in ncnn at present.** The conversion with `pnnx` contains tensors with five and six dimensions, ncnn knows four. Both trimap inputs are built but only tested with small test networks.
- **First start:** the graphics driver compiles the shaders of the network once, which takes some seconds in the background. Until then the picture stays transparent, with the note "Initializing AI engine…".
- **Premultiplication** is derived from file data and graph, not from the pixels. Many videos, most ProRes 4444 too, say nothing about their alpha: then set *Alpha Mode*. The setting converts nothing; premultiplied footage needs an Unpremultiply behind the source.

**Auto-snap / auto-connect**

- **Snapping only on letting go.** A cable snaps only if it is let go on the body of a node or at most 11 px beside a port. There is no larger catching area around the node. If nodes overlap, the topmost wins.
- **A fixed rule.** The port is chosen by this rule, without asking:
  1. a free port of the same kind (picture or mask),
  2. otherwise an occupied port of the same kind; the existing connection is **replaced**,
  3. otherwise any free port,
  4. otherwise any port.
- **What the rule means.**
  - A picture on a node with an occupied input replaces the input and does not go into a free mask input.
  - Merge, Switch, Dissolve and Contact Sheet always offer another free input, so nothing is replaced there.
  - For another port the cable must be dragged exactly onto it.
- **Curves are strictly separate.** A curve output (Math) connects only to falloff ports, and only a curve goes into a falloff port. Everything else is refused, also when dragged exactly.
- **Picture/mask is only a hint.** When dragged exactly onto a port the kind is not enforced. A picture may go into a mask input (then its alpha counts), a mask into a picture input or into Media Out (then the gray mask appears as a picture).
- **No targets without an input.** Media In, Media, Background and Math nodes have no inputs; a cable let go on them connects nothing. Mask generators accept only a curve (Falloff).
- **Loops are skipped.** If every port would form a loop, nothing happens on letting go over the body, without a message. Only when dragged exactly onto a port the note "would create a loop" appears.
- **No insertion into cables.** A node from the library lands unconnected. The node search (Tab) connects it with the chosen node but does not insert it into an existing cable.
- **Connecting by keyboard** exists only through the node search. Deleting works by Del/Backspace on a chosen cable or node.

### EXR sequences and AOVs

**Import:** one file of a numbered series (`shot_010.0001.exr`), a pattern (`%04d`, `####`, `<UDIM>`) or the whole selection in the Explorer becomes **one** entry in the media bin. EXR, DPX, TIFF, PNG, JPEG, TGA and BMP are recognized. In the context menu of the entry **Picture Sequence...** opens the settings: numbers found and gaps, frame rate, first and last picture and what to do with missing files: *Hold*, *Black*, *Checkerboard* or *Error*. All of it together is one string (`MediaAddress`), e.g. `C:/shots/a.%04d.exr|missing=black|rate=24|range=1001-1100|layer=depth`; it goes unchanged through clips, media nodes, decoders and projects.

**Playback:** for the decoder `SequenceStream` is a video like any other. Reading ahead on workers, RAM budget, scratch drive and zero-copy pool therefore hold without code of their own, and the GUI thread only asks (measured at most 0.014 ms per request).

| Level | Content for EXR |
|---|---|
| VRAM | only the layers of the current picture that the graph reads |
| RAM (`VulkanHostFramePool`, budget from Settings → Memory) | unpacked pictures per layer around the playhead |
| Scratch drive (NVMe) | what goes beyond that; read back without decoding again when scrubbing |

**Layers only on request:** every named layer of a file (single or multipart) is in the lists of the nodes. A layer is read only when a node needs it (Shuffle, Channel Copy, ZDefocus): the `GraphCompiler` follows the request back to the source and puts a media slot with `|layer=…` there. Reading one of 50 layers costs 1 ms instead of 55 ms for all. Transform nodes take all layers along, color nodes change only the picture.

- **Shuffle:** eight outputs (r g b a of two layers) times ten sources: four channels of `In 1`, four of `In 2`, the constants 0 and 1. A click in the matrix connects, dragging down connects row by row. `In 2` comes from the second input or, as long as it is open, from the first. What `Out 2` makes is a layer of that name for the following nodes.
- **Deep:** samples are no layers but a data stream of their own, see [Deep compositing](3d.md#deep-compositing).
- **Channel Copy:** fetches single channels (`depth.Z`, `mask.a`) from B into r, g, b or a of A. All other channels and layers of A stay.

**Data window:** pixels outside the format are kept. Nodes go on computing in shares of the format; whoever moves or undistorts the picture brings the margins in. The edge modes *Clamp* and *Mirror* refer to the edge of the whole raster.

**Export:** *OpenEXR sequence* writes one file per picture, on request with all layers that arrive at Media Out, see [Export](playback.md#export).

### ZDefocus

Depth of field from a depth layer (`blur.zdefocus`, kernels 60–63). The depth comes from the port *Depth* or, as long as it is open, from a layer of the picture itself (`depth.Z` from Render 3D, Shuffle or EXR).

- **Depth:** *Distance (Z)*, *Inverse Distance (1/Z)* or *Normalized 0…1* with near and far.
- **Focus:** *Focal Plane Distance*, *Depth of Field* (sharp range), *Size* and *Max Blur Radius* in pixels of the clip, up to 512 px. With the tool **Pick Focus** above the viewer a click reads the exact float value of the depth at that place and sets the focal plane; if it is animated, a key arises. The raster is read at full size on a worker, not the preview.
- **Bokeh:** circle or iris with 5 to 9 blades (curvature, rotation), *Anamorphic Squeeze* 1.0 to 2.0, *Cat's Eye* towards the edge of the picture, *Specular Gain* from *Specular Threshold* on.
- **No bleeding:** pixels before and behind the focus never share a coarse texel; a sharp foreground gives no color to the background. Large discs are gathered from coarser levels, so the cost grows only slowly with the radius.

| RTX 5080, per picture (`zdefocus_tests`) | without the node | 20 px | 100 px | 500 px |
|---|---|---|---|---|
| UHD | 6 ms | 39 ms | 43 ms | 57 ms |
| 8K DCI | 26 ms | 183 ms | 201 ms | 228 ms |

Measured with evenly changing depth. Per tile the kernel computes only the classes of blur that occur there; if the depth jumps everywhere, 8K DCI needs about 770 ms (`vulkan_tile_tests`).

**Limit:** the depth layer has one value per pixel. What a blurred foreground hides is not in the picture and is filled in from the neighbors.

### Optical flow, retiming and VectorBlur

**Optical Flow (`motion.flow`, kernels 69–76)** measures the motion of every pixel to the next frame and back. The picture passes unchanged; the measurement runs only if a node or the export asks for one of the layers.

| Layer | Content |
|---|---|
| `velocity` | X, Y: pixels to the next frame, right and up (like Render 3D) |
| `velocityback` | the same from the next frame back |
| `occlusion` | R: hidden in the next frame, G: pixel of the next frame that is still hidden here. Hidden means: the ways there and back lie further apart than *Occlusion Threshold* |

- **Method:** variational after Brox, from coarse to fine, with robust weights on data and smoothness. Before that the brightness is freed from local mean and contrast, so a change of light hardly disturbs.
- **Accuracy** (`optical_flow_tests`, *Half*): 0.09 to 0.15 px on average for shifts up to 40 px, rotation and zoom. With *Full* about a third of that at four times the number of pixels.
- **Limit:** small things that move further than they are large get lost on the coarse levels. Areas without detail take on the motion of their surroundings.

**OpticalFlow Retime (`motion.retime`, kernel 77)** shows its input at another time. Between two frames a new picture arises: both are warped along the motion, hidden places come only from the picture in which they can be seen.

- **Speed:** 0 to 1000 % from *Start Frame*. Keys give a ramp; the sum of the speed up to the frame is shown.
- **Source Frame:** the shown frame itself, also with keys (`12.5` = middle between 12 and 13).
- **Footage Rate:** for material with fewer pictures per second than the timeline (24 → 60 or 120). The timeline repeats such pictures; Retime computes the missing ones instead. *Conversion* of the timeline must be set to the previous frame for this, not to *Blend*.
- **Artifact Suppression:** how strongly the *Fallback Blend* (dissolve or nearest frame) takes over where the pictures do not match along the motion, at a cut for instance.
- Other layers of the input (depth, normals) come from the nearest whole frame, they are not mixed.

**VectorBlur (`motion.vectorblur`, kernels 78–80)** is motion blur along a vector layer. The vectors come from the port *Vectors* or, as long as it is open, from the picture itself: from Optical Flow, Render 3D or an EXR. Which layer and channel is X stands in the node (`velocity.X`, `forward.X` …), Y is the channel after it.

- **Shutter Angle** 0 to 360°, **Shutter Offset** shifts the shutter against the frame (0 = centered), **Samples** 8 to 32, **Softness** softens the assignment at edges, **Vector Scale** for vectors in another unit or direction.
- It computes premultiplied; a moving object keeps its weight and gets no dark edges. Without depth it is unknown what lies in front: moving background can shine over a still foreground.

| RTX 5080, UHD, per picture | Time |
|---|---|
| Optical Flow (*Half*) and VectorBlur | 15 ms |
| In-between picture with OpticalFlow Retime (*Half*) | 16 ms |

### Roto and RotoPaint

Both nodes hold a `RotoDocument` (layers, shapes, strokes) as pure data; tools appear in a bar above the viewer as soon as one of the nodes is chosen.

**Roto (`mask.bezier`, kernel 30)**

- **Points in the viewer:** drag points, handles and the feather handle, Alt breaks a point, dragging the area or curve moves the shape. Ctrl+click on the curve inserts a point, on a point deletes it, Shift+click extends an open path.
- **Keys:** a shape has poses (all points, tangents and feather) and a time curve between them: Linear, Smooth, Hold or free in the curve editor. An animated shape gets a key by itself when dragged.
- **Ripple Edit:** with the button on, every change is added to all keys of the shape.
- **Tracker:** a Camera Tracker (2D) or Planar Tracker hangs on the port *Tracker*. Single points, shapes or whole layers follow it; nothing jumps when binding.
- **Motion blur:** the shape is computed at several times of the open shutter and averaged (*Samples*, *Shutter Angle*).

**RotoPaint (`composite.rotopaint`, kernel 64)**

- **Strokes** stay data: position, size, hardness, opacity, color (also above 1), blend mode and range of pictures (all, one, from–to) can be changed later. *Erase* leads back to the input bit for bit.
- **Clone** takes the picture from another place (Ctrl+click sets the source, the crosshair can still be moved), if you like with rotation and scale; **Reveal** takes the same place. If a tracker is bound, the source follows the motion too: from the other picture comes the place that lay under the stroke there. The source is the painting so far, the input or `Bg2`, each shifted by any number of pictures. That is how a wire disappears with the picture of four frames later.
- **Computation:** `PaintProgram` puts all strokes of a run into a grid of tiles. A pixel sees only the strokes of its tile, a new source starts a new pass. The GUI thread paints nothing. A picture with 200 strokes needs 9 ms at UHD (6 ms without) and 33 ms at 8K DCI (25 ms without).

**Limit:** pen pressure is saved and rendered (`RotoStroke::Point::pressure`), the viewer at present draws with the mouse, so with full pressure.

### Lens Distort, Grid Warp and Corner Pin 2D

- **Lens Distort:** Brown-Conrady with K1, K2, K3, P1, P2, center and squeeze (anamorphic); radius 1 is the corner of the picture. *Undistort* removes the distortion, *Redistort* brings it back at the end, *Generate STMap* outputs the coordinates (red = x, green = y from below). *Keep Overscan* enlarges the raster in steps of 1/16 (at most 50 % per side), so that no pixel is lost when undistorting; there and back stays below a deviation of 0.0001. The STMap needs 32-bit float.
- **Grid Warp:** a bicubic mesh of Bézier patches, 3 × 3 to 32 × 32 points. Source and target mesh are dragged in the viewer, Shift chooses several points, the handles are tangents. The target mesh gets keys. *Mix* blends to the original, *Warp Amount* moves the mesh itself. The inversion runs on the GPU (start value from a grid, then Newton steps), default filter Catmull-Rom.
- **Corner Pin 2D:** four *From* points onto four *To* points. When shrinking, the kernel averages over the footprint of the pixel (anisotropic) and changes to a smaller level of the picture for distant parts. *Motion Blur* computes 8 to 16 points in time per picture on the path through the pictures before and after. At the port *Tracker* it takes the corners of a planar tracker or moves its own with it.

Cost at UHD (RTX 5080, with upload and readback; without the node 25 to 28 ms): Lens Distort 32 ms, Grid Warp 32 × 32 28 ms, Corner Pin 27 ms, with 16 points in time 30 ms.

### Media Out: deterministic

What the viewer shows is always exactly what the wiring says. There are no hidden fallbacks:

| State of the graph (`EffectStack::outputState`) | Media Out shows | Note below the graph |
| --- | --- | --- |
| `Connected`: the path from Media Out to the sources is complete | the computed picture | – |
| `MediaOutOpen`: nothing at Media Out | transparent (`EffectChain::blank()`, a fill 0, 0, 0, 0) | "Media Out is not connected …" |
| `InputOpen`: a required input on the way is open (or a loop from a file) | transparent | names the node with the open input |
| empty graph (no node) | the clip as it is (Media In = Media Out) | – |

- **The clip is not passed through:** formerly a clip with an open graph ran through unprocessed. That looked like a result and was none. Now `chain()` compiles an open graph program to exactly one transparent fill, the same on GPU and CPU reference. The same holds for a curve or motion that got into Media Out or a picture port by mistake.
- **No pictures of another time:** `MediaFrameSources::frame()` returns only the picture of the wanted frame for media nodes. Paused, it must be exactly this frame, while playing at most 250 ms old. Otherwise `null` comes, and the slot stays transparent until the picture is decoded. The ready handler then composes anew at once (`refreshViewersAfterPipelineChange`). Before that the picture decoded last jumped in briefly when a new clip was dragged into the graph, even one of another moment.
- **In sync with every change:** dragging a cable, deleting a node, dragging a clip into the graph and settings all run through `applyScopedStack` → `refreshViewersAfterPipelineChange`. That builds the processing of the shown frame anew, updates the 2D/3D switch and the simplified 3D view.

### Composition tool

**Edit page → left panel → Effects → Composition → "Composition"** (double-click or Enter) opens a free compositing window (`App/Effects/CompositionWindow`):

- **Free:** a tool window of its own, freely movable and scalable, also on a second monitor. Place and size are remembered (`QSettings` `workspace/compositionGeometry`).
- **Empty working area:** a clip without effects opens as an empty graph, only Media In → Media Out. If the clip already has a graph, the window shows exactly that.
- **Leads cleanly to Media Out:** the window contains the same editor as the Effects page (`EffectsPanel`: library, node graph, parameters) and is bound to the **same** clip graph. Every change goes through `applyScopedStack` to the clip, both views are filled from it. So there is one graph and one Media Out; viewer and export show what Media Out shows. The header names the clip, the status below the graph the state of Media Out.
- **Keyframes at the bottom:** the key timeline (`KeyframeStrip`) of the chosen node over the whole length of the clip, with key jump and Auto-Key as on the Effects page. A click on the strip sets the playhead.
- **Shortcuts:** the graph shortcuts (Ctrl+0, Ctrl++, F, Alt+arrows …) also hold in the composition window (`ShortcutManager::addWindow`). They act on the graph of the active window (`MainWindow::activeGraph`).

**Composition as a clip:** the tool can be dragged from the list onto a video track of the timeline. A **composition clip** of default length arises at the place of the drop (if room is short, directly behind the clip there, as with media). Audio tracks refuse it.

- **What it is:** a generator clip with the source `TimelineWidget::CompositionSource` (`composition://`). Media In is a transparent picture in the timeline format (`setCompositionSize`, follows the timeline settings; all composition clips share one picture). Its graph (the clip effects, empty at first: Media In → Media Out) makes the picture, e.g. Render 3D, media nodes, masks. Without nodes it is transparent and lets the tracks below through.
- **One path:** for viewer, transitions and export it is a still clip (`stillMedia`); there is no special way. Trimming, moving, cutting, fades and transitions act as with every clip. In the timeline and the composition window it is called "Composition" (`TimelineWidget::sourceName`).
- **Project:** the clip is saved with its graph. It is no media bin entry; on opening, `loadClips` registers the picture again.

### Node Viewer (second viewport of the Effects page)

Only on the **Effects page** two viewports stand side by side (`viewerArea`, a splitter). All other pages have one.

- **Left: render output.** As before it shows the finished picture of Media Out: *Simplified* (fast preview) or *Real Render*, 2D or 3D.
- **Right: Node Viewer** (`App/Effects/NodeViewerPanel`). It shows exactly one node with its tools and its state. To open it:
  - drag a node out of the graph beyond its edge and let go in the Node Viewer (MIME `application/x-yosu-graph-node`; inside the graph the drag moves the node as before), or
  - right-click on a node → **"View in Node Viewer"**. That also works in the composition window; it then opens the Effects page.

  The node shown is chosen at the same time: its parameters, the tracker panel and the key timeline follow it. **Clear** empties the Node Viewer.

**What a node shows** (`viewNode`, `backend/Effects/Stack/NodeView`):

| Node | View |
|---|---|
| Picture and mask nodes (Blur, Merge, Ellipse …) | their own output picture: the same graph but with Media Out at this node, so exactly the passes up to there. Grade, fades and partner clip are missing (`TimelineComposer::composeNodeView`). |
| Media In / Media Out | the picture of the clip at the input or at the output |
| Camera Tracker (2D) and (3D) | the footage at their source input (open = Media In) with their overlay: search areas, tracks, error lines, floor grid. Without footage (generator) a note; for Media In of a composition clip the note to connect the shot as a media node. |
| 3D nodes | their scene in a 3D viewport of its own (`EffectStack::sceneOfNode`); the shading follows *Simplified* |
| Math (curve) | no picture, only a note; the curve is in the parameter panel |

**Tools:** mask handles, tracker regions and the camera track overlay are drawn where the chosen node is shown. If it is in the Node Viewer, its overlay lies there and not on the render output. After **Clear** it returns to the render output.

**Info rows** (`nodeInfo`) below the picture:

- name, output stream, state (on/off), whether the node is rendered
- every input with its source or "open (required)"
- keyframes, and whether one lies on this frame
- for trackers the analysis: range, error, lens, and for this frame "solved" or "gap: …" with the reason
- the frame and whether the picture is complete; otherwise "transparent" with the open node

**Limits:**

- The picture comes only through the GPU viewer path (Vulkan); without it a note stands there.
- The clip of the node must be the topmost at the playhead. If the edited clip changes, the Node Viewer is emptied.
- Tests: `effect_catalog_tests` (`testNodeView`: what every kind of node shows, unchanged clip graph, info rows with tracker gap, composition without grade and fades) and `timeline_widget_tests` (second viewport only on the Effects page, drop of a node, info rows, overlay in the Node Viewer instead of the render output, Clear, margin for dragging out).
