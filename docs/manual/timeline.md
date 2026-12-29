## Timeline, left panel and transitions

This chapter describes how the left panel, timeline editing, fades, transitions and their preview are used and how they work. How the pictures arise on the GPU is under [Effects per clip, free order, transitions](effects.md#effects-per-clip-free-order-transitions).

### Left panel

```text
Left panel                              Effects page
┌───────────┬─────────────────────┐     ┌──────────────┬──────────────────┐
│ [Media]   │ Media bin           │     │ [Transition] │ Fade In          │
│ [Effects] │ or Effects page     │     │ [Template]   │ Fade Out         │
│  SideRail │                     │     │ [Title]      │ Cross Dissolve … │
│           │                     │     │ [Composition]│ Composition      │
└───────────┴─────────────────────┘     └──────────────┴──────────────────┘
```

- An icon menu stands at the left of the dock (`SideRail`, vector icons with names below, exactly one entry active), like the bar at the bottom. **Media** shows the project bin, **Effects** the effects page of the timeline. The title of the dock follows the page; internally the dock is still called `projectDock`, so that saved layouts fit. There is no separate effects window under **Window** any more.
- The **Effects page** (`App/Effects/TimelineEffectsLibrary`) has a `SideRail` of its own with four categories, each with its own list:
  - **Transition:** Fade In, Fade Out and the [17 transitions](#the-kinds-of-transition). Every entry can be dragged onto the timeline (MIME type `TimelineEffectMimeType`, content the effect id such as `fadeIn` or `push`).
  - **Template** (icon `category-template.svg`): finished graphs from the lower third to coupled simulations, see [Titles, templates and text](#titles-templates-and-text).
  - **Title:** eight finished titles, see [Titles, templates and text](#titles-templates-and-text).
  - **Composition** (icon `category-composition.svg`): the **Composition** tool. Dragged onto a video track (MIME type `TimelineCompositionMimeType`) it becomes a **composition clip**; double-click or Enter opens a free compositing window for the clip at the playhead, see [Composition tool](effects.md#composition-tool).
- Modules: `App/Workspace/SideRail` (reusable icon menu, `addEntry`, `setHandler`, `setCurrent`), `App/Workspace/LeftPanel` (menu + pages, reports the change of page), `App/Effects/TimelineEffectsLibrary` (categories and lists). The icons are under `Workspace/Icons` (`page-media.svg`, `page-effects.svg`, `category-transition.svg`, `category-template.svg`, `category-title.svg`, `category-composition.svg`).

### Editing the timeline

- **Room to place things:** behind the last clip the timeline always shows at least 10 s or 480 px of empty space (`contentEndFrame`).
- **Click on a video clip:** selects it, shows it in the viewer and makes it the target of the Color and Effects pages (held in the clip selector; back with "Top clip at playhead"). This is the selection for editing and VFX; the cut preview when a transition is placed is separate from it (see below).
- **Fade points:** every video clip has a white point at the left and right of its upper edge. Dragging inwards lengthens Fade In or Fade Out frame by frame, a tooltip shows the length live ("Fade In: 12 frames (0.50 s)"). Dragging neither trims nor moves the clip. There is no point at an edge with a transition.
- **Track header:** the eye or **M** hides or mutes a track, **S** is solo, the lock locks it. Locked tracks stay as they are in every edit, also with ripple, trims and F9 / F10 / F11. On audio tracks mute and solo are the same as in the mixer. Headers and ruler stay in place while scrolling.
- **Order:** audio tracks mirror the video tracks: V1 V2 V3 V4 | A4 A3 A2 A1. The lowest video track touches the topmost audio track, new tracks of both kinds come into the middle.
- **Adding, moving, removing tracks:** **+ Track** at the upper left or a right-click on a track header. All of it can be undone; a removed track returns with its clips and channel strip. At least one track of each kind remains, locked ones cannot be removed.
- **Source patching:** the labels **V1** and **A1** left of the track headers show where F9, F10 and F11 cut to. Dragging or a click on a track moves them. The sound follows the picture to the track of the same number until it is moved itself; equal numbers couple both again.
- **Picture and sound belong together 1:1:** a clip with sound on V4 puts its sound on A4. Missing tracks arise in the same undo step, also the other way round when dropped on a high audio track. If the audio track there is occupied or locked, the sound takes the next free one with a higher number or a new one; existing sound is never overwritten. Only the explicit patch of an overwrite replaces what lies on its target. Several sound tracks of a file (four mono tracks, say) go to consecutive audio tracks and stay linked. If a clip is dragged to another track later, its sound stays where it is.
- **Channels of a track:** the triangle in the header of an audio track unfolds it: a row with waveform, mute, solo and level for every channel of the source (L, R, C, LFE …, also 7.1.2 and 9.1). A multichannel file stays one clip on one track. Unfolding belongs to the view; mute and solo of the channels belong to the mix, act without interrupting the sound and also hold in the export.
- **Names:** tracks are called V1 … Vn and A1 … An. A name of your own (double-click on the name or right-click on the track header) stays with the track when it moves.
- **Zoom:** continuous from the whole film to 160 px per frame, with `Ctrl+wheel` around the pointer (`Shift+wheel` scrolls), `Shift+Z` fits the timeline. `Ctrl+Shift+wheel` or the slider in the toolbar changes the track height from 22 to 180 px.
- **Switching a clip off and on:** `Shift+D` takes the selected clip with its linked sound out of picture and mix without removing it.
- The former transition bar below the tools (type, length, Apply, Remove) and the fade/dissolve fields in the Inspector are gone; their functions are in the effects panel, on the timeline and in the Inspector section "Effect".

### Several clips, copying and pasting

- **Selecting:** a click selects one clip, `Ctrl`+click adds or removes one, `Shift`+click selects everything up to there, dragging on empty ground draws a frame, `Y` selects everything from the playhead on. Moving, deleting, switching off and copying act on all; with linked editing the linked sound comes along. A move succeeds completely or not at all, groups overwrite nothing. With several clips selected the Inspector changes all at once; if their values differ, it says so.
- **Pasting:** `Ctrl+V` overwrites from the playhead, `Ctrl+Alt+V` pushes everything behind it to the right, `Ctrl+Alt+D` duplicates. The clips go to their tracks; missing tracks arise in the same undo step. It also works into another timeline or another project, with the frame rate converted including keys.
- **Closing gaps:** **Timeline → Pack Selected Clips Sequentially** puts the selected clips of a track one after another without gaps.
- **Attributes:** `Alt+V` gives look, effects, grade or fades of the copied clip to all selected ones.
- **Measured** with 10,000 clips: moving a group 0.7 ms, copying 1.4 ms, pasting over 10,000 others 20 ms, dragging a frame 1 ms per mouse move.

### Several timelines

The tabs above the timeline show all timelines of the project. **+** adds one, a double-click renames, a right-click duplicates or deletes, dragging sorts. Each has format, mix, target tracks, undo, zoom and playhead of its own; media, 3D scene and multicam groups belong to the project. The open one is exported.

Parked timelines are immutable values (`TimelineRecord`). A change only swaps pointers and costs 0.9 ms with 5000 clips; the undo steps of all parked ones together occupy at most 32 MB. The file format remains version 1.

### Multicam

1. Select recordings in the media bin (2 to 16), right-click → **Create Multicam...**
2. Synchronize by **timecode** (also across midnight), **sound**, **markers** or start of file. The sound match compares the course of loudness (200 values per second) and bears other levels, noise and reverb. What does not fit safely is named and put at the start. The offset of each angle can then be moved by hand; undo brings the clips back, but not the offset of the group.
   If the timecodes do not fit together (camera clocks never set), the dialog proposes the sound; angles that ran at the same time as no other are named.
3. In the **Multicam** panel (**Window** menu, beside the project panel when first opened): **Add to Timeline**, play and cut with `1` to `9` or a click. `Alt`+click changes the whole clip. The chosen sound runs through, every cut is one undo step.

A clip straight from the media bin counts too if its file is an angle of a group, and so does a clip below a title. If an angle has no picture just now, the reason stands there (*Begins in 3.0 s*, *Ended 2.0 s ago*, *Loading*). Without a clip at the playhead the panel shows the time at which most angles run.

A multicam clip is an ordinary clip whose file is the angle shown, plus group and offset (`MulticamRef`). Playback, effects and export therefore need no special case. Angles lie on whole frames of the timeline, so at most half a frame beside the time found. If a recording ends before the clip, the rest keeps its angle; clips with a changed speed keep theirs entirely.

**Measured** on the development computer: sound match at most 12.5 ms off (with strong reverb), two hours against two hours in 0.4 s; nine angles in 1920 × 1080 at 24 pictures per second complete, the interface occupied for at most 14 ms; a change of angle during playback 0.5 ms.

Projects also open in older versions of the program. Those show only the open timeline and lose the others when saving.

### Exchange and conform

**File → Import Timeline...**, **Conform Timeline...** and **Export Timeline...** connect the program with other editing systems.

| Format | Read | Write | Notes |
|---|---|---|---|
| OpenTimelineIO (`.otio`) | yes | yes | read back with the official Python libraries |
| EDL CMX 3600 (`.edl`) | yes | yes | one file per track where the format can do no more; read at the frame rate of the open timeline, because an EDL names none |
| AAF (`.aaf`) | yes | yes | linked media, transitions, markers; read back with `pyaaf2` |
| FCPXML (`.fcpxml`) | yes | yes | the older XML of Final Cut Pro 7 / Premiere (`xmeml`) is not read |

- **Conform** looks for the original of every clip: by path, timecode, reel and name. If several files fit, the question stays open instead of guessing. **Search Folder** adds folders, **Reference Film** compares the first and last picture of each clip with a finished film.
- **What a format cannot carry** the export names in a list at the end. Speed ramps become pieces of constant speed; effects and grades do not travel along.
- **Measured:** matching large collections about 30 ms (before 27.7 s with a quadratic comparison).
- **Not tested:** opening in Avid Media Composer, Pro Tools and Final Cut Pro themselves; these programs were not available.

### Autosave, moved media, crash reports

- **Autosave:** every minute (**Edit → Settings → Saving**, 0 = off) a thread of its own writes a version into the user folder, never into the project file. The interface only hands over a snapshot (0.5 ms with 10,000 clips). **File → Restore Version** opens one of the last 50 versions (at most 256 MB per project). After a crash the next start offers the last state.
- **Moved media:** if something is missing on opening, the list of missing files appears (later **File → Find Missing Media...**). **Search Folder** searches a folder, **Locate** points to one file and finds those that moved with it. Name, size, folder, length, timecode and reel are compared; a file of the same name that is another one is not taken. If the whole project folder moves, nothing needs to be done. All timelines and multicam groups follow in one step.
- **Crash reports:** **Help → Crash Reports...** shows the last ten: cause, call stack with function names (from the `YosuVFX.pdb` that comes along, otherwise module + offset), last messages, a minidump on Windows. Nothing leaves the device. The version for macOS and Linux is written but not yet tested on such devices.

### Editing and navigation

All keys can be changed under **Edit → Settings → Keyboard Shortcuts**. Transport, arrow keys, I/O and timecode entry act on the source monitor while it has the focus, otherwise on the timeline.

| Key | Effect |
|---|---|
| `L` / `J` | forwards / backwards; every further press doubles: 1×, 2×, 4×, 8×, 16× |
| `K` | stop at once |
| hold `K` + `L` / `J` | one frame on / back, held slow motion |
| hold `K` + wheel or drag | continuous jog (6 px per frame) |
| `Shift+S` | audio scrubbing on / off |
| `I` / `O` | in / out point |
| `F9` / `F10` / `F11` | insert / overwrite / replace from the source monitor |
| `T` | trim tool: ripple → roll → slip → slide (back with **Select**) |
| `N` | snapping on / off (magnet); `Alt` or `Ctrl` while dragging bypasses it |
| `Ctrl+Z` / `Ctrl+Y` | undo / redo (also `Ctrl+Shift+Z`) |
| `Ctrl+C` / `Ctrl+X` / `Ctrl+V` | copy / cut / paste clips (overwrites); `Ctrl+Alt+V` pushes the rest to the right |
| `Ctrl+Alt+D` / `Alt+V` | duplicate selection / paste attributes |
| `Y` | select all clips from the playhead on |
| `1` … `9` | multicam: cut to the angle (with the panel open) |
| `M` / `Alt+M` | marker on the timeline / on the selected clip |
| `Shift+M` | edit the marker at the playhead (name, note, color, duration, delete) |
| `Ctrl+Left` / `Ctrl+Right` | previous / next marker |
| number pad | type a timecode: `1500` = 15:00, `+120` = 120 frames on, `-24` back; `Enter` jumps, `Shift+Enter` moves the selected clip, `Esc` cancels |

- **Sound while shuttling:** from 0.25× to 4× forwards and backwards at the same pitch (grains of 50 ms with WSOLA), above that silent. While scrubbing the place under the playhead sounds briefly as a loop.
- **Source monitor:** a double-click in the media bin opens video, sound or image to the left of the main viewer, with its own small timeline, playhead and in/out. **V** and **A** choose what goes into the timeline. Its sound runs through the same audio engine as the timeline, also with J-K-L and scrubbing, and on the same device (speakers or headphones, chosen in the mixer); files with more than two channels are heard like a surround mix. Only one of the two monitors sounds at a time: the one that is played or clicked.
  - **Insert** pushes everything from the playhead on all unlocked tracks to the right and splits clips. **Overwrite** replaces what lies there; nothing moves. After that the playhead stands behind the new clip, the next cut joins on.
  - **Replace** exchanges the clip under the playhead at exactly its length. The picture at the playhead of the source then lies at the playhead of the timeline. If the source is not long enough for that, nothing happens and the status bar names the reason.
- **Trim tools:** dragging at one half of a clip picks the nearer edge. **Ripple** changes one edge, everything behind follows. **Roll** moves the cut between two clips. **Slip** exchanges the section of a clip at a fixed place. **Slide** moves the clip, the neighbors make up for it. `Esc` cancels any drag. With linked editing on, linked clips follow.
- **Undo / redo:** `Ctrl+Z` and `Ctrl+Y` hold for everything on the timeline in one order: cuts, trims, moves, fades and transitions, markers, in/out, node graph, color grade and audio mix with keys. A whole drag is one step; the Edit menu names it. Ripple and insert take along the markers of the timeline and the keys of the unlocked audio tracks, and undo brings them back.
- **Snapping:** clips, trims, the dragged playhead and audio keys snap within 9 px to cuts, playhead, in/out and markers; a yellow line across all tracks shows the place.
- **Audio keys:** small ◆ at the bottom of the audio track show room (cyan), volume (green) and LFE (orange). Dragging moves them, also to picture cuts, a click jumps there. The **◆** button hides them.
- **Split trim preview:** while dragging, the main viewer shows the last picture of the outgoing clip at the left and the first of the incoming at the right (with slip the first and last of the clip itself), with effects and grade, plus the offset as timecode (`+00:00:00:12`).
- **Timecode:** 29.97 and 59.94 fps count as SMPTE drop frame (`;` before the frames), all other rates without.
- **Markers** have name, note, color and duration. Clip markers hang on the picture of the source and stay there when trimming and moving. Markers, tracks (order, lock, mute, solo) and target tracks are in the project under `editing`; older projects without a track list open with four and four tracks.

**Hot and cold (SoA).** What every picture and every mouse move needs lies in `TimelineLanes` as flat arrays: start, end, link, flags and the index of the clip. The arrays are grouped by track and sorted by start inside it; a track is a range (`firstClip`, `clipCount`), every question to it a binary search. Paths, effects, grades and markers stay in `TimelineClip`. These records are the source, the arrays arise anew after a change with the first question. Measured with 128 tracks and 19,200 clips: playhead on all tracks 1.3 µs, snapping per mouse move 0.04 µs, snap targets at the start of a drag 0.5 ms, rebuilding 0.4 ms (449 KB). Only tracks and clips in view are drawn: 1.4 ms with 8 tracks, 2.2 ms with 128 tracks and 5120 clips.

**Structure.** `TimelineEdits.h` and `TimelineModel` compute without Qt. A running trim is a flat table (`TrimSession`): start, length and source start of every clip taking part are linear in the distance dragged, distance 0 restores everything. Measured with 4000 clips: start 0.6 ms, 5 µs per mouse move. `TransportControl` translates keys and wheel into the interface `Target`, which timeline and source monitor both offer. `TrimPictures` has one decoder per side where only the newest request counts; fast dragging therefore does not pile up.

`TimelineHistory` compares after every edit with the state recorded last and stores only the difference (`TimelineChange`): moved clips as numbers, changed ones as a clip. No edit has to report what it touched. Controls on a clip are the exception: they are recorded only after letting go, as one step, and then only this clip is compared. Limits: 200 steps, 32 MB. Measured with 5000 clips that all move: recording 0.1 ms, undo below 0.1 ms, 195 KB; a single clip costs less than 2 KB. `TimelineSnapEngine` collects the targets once at the start of the drag (0.1 ms) and searches binarily per mouse move (below 0.1 µs).

### Fades and transitions by drag and drop

1. Drag an entry from **left panel → Effects → Transition** onto a video clip.
2. The nearer half of the clip decides the edge. A transition at the end of A and at the start of B is the same cut; Fade In always goes to the start of the clip, Fade Out to the end.
3. While hovering the timeline shows the result in advance, with the reason as text above the clip:
   - **green:** allowed, the area shows place and length;
   - **yellow:** allowed with a note (shortened, replaces an existing effect, too little material beyond the cut);
   - **red:** blocked, the drop is refused (forbidden cursor) and explained in the status bar.
4. After the drop the playhead jumps to the edge (to the cut with a transition, into the middle of the fade with a fade): the preview of the cut in the viewer.

Length on drop: one second (`defaultEffectFrames`), shortened to what fits. Removing: right-click on the clip ("Remove Fade In", "Remove Push at the clip start" …) or **Remove** in the Inspector. `Ctrl+D` puts one second of cross dissolve at the cut nearest to the playhead, by the same rules.

### Rules before every drop

`App/Timeline/TimelineEffectRules` (`evaluate` returns verdict, text, target clip, edge and length; a pure function on the model):

| Rule | Behavior |
|---|---|
| Transitions only for video clips | Audio clips accept fades but no transitions (blocked). |
| Fade and transition at the same edge | blocked, e.g. "Fade Out can't be combined with a transition at the same clip end." Holds in both directions. |
| Transition without a neighbor | blocked: a transition needs a clip directly at the edge on the same track. |
| Minimum length | Fades and the transition parts inside a clip are together never longer than the clip; the length is shortened (yellow) or the drop blocked if nothing fits any more. |
| Material beyond the cut (handles) | if the source of the outgoing clip after its out point or of the incoming before its in point is too short, the preview warns (yellow); the edge frames are held. Stills count as unlimited. |

The same rules limit dragging the fade points, dragging the transition edges and the length in the Inspector.

### Inspector: clip

A click on a clip shows only what belongs to it at the right in the Inspector (`App/Inspector/ClipInspector`):

| Selection | Sections |
|---|---|
| Video, image, title | **Transform** (position in px and normalized, scale with lock proportions, rotation, anchor, flip, **Scaling** *Fit / Fill / Stretch / None (1:1)*), **Cropping** (four sides, edge softness), **Composite** (opacity, the 19 blend modes of the Merge node), **Retime** (speed, reverse, interpolation hold / nearest / blend) |
| Titles also | **Typography**, **Transform**, **Fill**, **Outline**, **Drop Shadow** of the text node; with several texts a list chooses the text |
| Sound | **Volume** (−∞ to +24 dB), **Fades** (frames and ms), **Track** (pan or X / Y / Z / radius, LFE send, routing), **Channels** (mute and solo per channel) |
| all | **Source**, read only: resolution, codec, color space, frame rate, length, sound |

- **Resetting:** double-click on the control or its label.
- **Keyframes:** ◇ sets a key at the playhead, ◆ removes it. As soon as a value has keys, the curve editor appears below it; both show the same data. Speed, fades, pan and the values of a transition have no keys.
- **Signs:** +X goes right, +Y down, a positive rotation clockwise, the same for clip, text node, masks and Transform node. Rotation and scale go around the anchor; for text it counts in px from the origin of the text block.
- **Scaling and aspect ratio:** *Fit* shows the whole picture, *Fill* covers the format, *Stretch* fills it regardless of the aspect ratio, *None (1:1)* puts one pixel of the file on one pixel of the timeline. In every mode the whole picture of the file is kept: what sticks out comes into view when moving, rotating and shrinking. See [Data window and display window](effects.md#data-window-and-display-window).
- **Undo:** a drag of a control is one step. It arises 0.7 s after the last value as soon as no mouse button is held, or at once before any other edit.
- **While dragging** only the value is written and the picture computed anew: no comparison of history, no rebuilding of track data, no new text atlas, no restart of the decoder. Measured over 200 values with 400 clips: 0.05–0.2 ms per value on average, at most 0.6 ms.
- **Track** and **Channels** hold for the whole track, as in the mixer.
- **Retime** changes the length of the clip (double speed = half as long) and moves keys and markers along. If the source ends or the next clip begins earlier, it is limited there. Every speed is computed from the original clip, so back to 100 % gives exactly the old clip; that holds until the project is closed. The sound keeps its speed; if it was linked, the link is released and the status bar says so.
- **Picture below the clip:** if a clip is smaller, cropped, transparent or has a blend mode, the clips of the tracks below appear.
- **Invisible clips** (opacity 0, cropped away entirely or completely outside the picture) are neither decoded nor computed, in viewer and export. They can still be edited.
- Data: `backend/Effects/Catalog/ClipLook` (transform to blend mode and volume as one effect instance with keys), `backend/Time/ClipRetime`. An unchanged clip stores none of it.

### Titles, templates and text

- **Placing:** drag an entry of the category **Title** or **Template** onto a video track. A composition clip arises whose graph consists of ordinary nodes with finished keys; everything in it can be changed in the Inspector and on the Effects page. Dragged onto the node graph, the nodes come into the graph shown.
- **Eight titles:** Clean Title, Centered Headline, Cinematic Fade & Tracking, Typewriter Reveal, Glitch Reveal, 3D Metallic Extrude, Kinetic Subtitles, Textured / Video-Fill Title (fills the letters with an image or video).
- **Overlays:** lower thirds (Glass, Panel, Line, Badge), Callout Pin and Callout Frame, Split Screen 2× / 3× / 4×, safe zones (Broadcast, 9:16, 4:5, 1:1), letterbox 2.39 / 2.00 / 1.85 and Film Frame. Lengths hold for 1080 lines and adapt to every format.
- **Replacing instead of stacking:** a title dragged onto a clip with a title takes its place. Effects that do not belong to the old title stay.
- **Cinema templates:** *Look* templates lie on the clip below.
  - **Documentary:** Investigative Clean Look, Archival Map / Document Callout, Lower Third Split Bar, Data Counter & Timeline Bar, and as 3D scenes: a map zoom with pins, haze and labels, an investigation wall with threads, a chapter card.
  - **Thriller:** Cold Teal & Tungsten Grade, Anamorphic Night Flare & Halation, Hand-Held Micro-Shake, Tactical Surveillance / HUD.
  - **Blockbuster:** Anamorphic 2.39:1 & Lens Breathing, Bleach Bypass Action, Dreamy Highlight Glow, Speed Ramp & Impact.
  - **Science Fiction:** Studio Intro (the opening of the demo), Hero Reveal with anamorphic flares, a hologram with a HUD whose displays follow a camera tracker.
  - **Music Video:** Liquid Chrome Type (3D type in time), RGB Prism Echo & Halation Flash, VHS on a CRT, Super 8 Reversal Film.
  - **As a container:** most of these templates come as one VFX Subnet; a double-click shows its nodes.
  - **Shatter title** (`title.shatter`): the impact breaks the type into rigid bodies, with a dust volume, flash, lens flare and ZDefocus.
  - **Measured** (HD with ProRes export, RTX 5080): Studio Intro 79 ms per picture, map and Hero Reveal 70, investigation wall 48, the others 25 to 45.
  - **Credits:** Scrolling Credits, 3D Crawl.
  - **Hero Shots** (finished graphs with simulation and 3D): Volumetric God-Rays & Dust, 3D Screen Replacement & HUD, Explosive Debris & Pyro Impact, Deep Foggy City Parallax. 21 to 38 ms per picture in HD, including the ProRes export.
  - **Coupled Simulations** (finished graphs in which several systems mesh; time per picture in HD with simulation and ProRes export):
    - *Wrecking Ball* (270 ms): a ball on a simulated rope breaks through a glued wall; splinters and dust.
    - *Blast Front & Banners* (270 ms): fire bursts a block, the pressure wave throws crates and fills two banners.
    - *Storm Cargo* (110 ms): crates fall into a swell, splash and drift; ocean, liquid, spray.
    - *Title in the Sand* (735 ms): letters fall into a bed of sand, dust drifts away in a field.
    - *One Field Drives All* (105 ms): one FieldExpression moves embers, smoke, ribbons and floating bodies; *a*, *b*, *c* change them.
    - *Soft Landing* (270 to 380 ms): soft and hard balls fall into a net, with path tracing.
  - **Water Simulations** (finished graphs; a double-click on the Simulation Subnet shows the nodes of the liquid): *Water Collision* (a wall of water hits ball, pillars and block), *Breaking Waves* (a paddle makes waves that break on the beach; its expression decides height and rhythm), *Shallow Water & Lights* (drops in shallow water, three colored lamps with caustics, path tracing). In HD with simulation and ProRes export about 60, 80 and 880 ms per picture. The bake covers 240 frames; for longer clips raise *End Frame* at the Simulation Subnet.
- **Scrolling Title** (`text.credits`): rolling credits over the background. `Role | Name` gives two columns, `# Cast` a heading, a line `[logo]` the place for the picture at the input *Logo*. *Pixel-Step Locking* moves every picture by the same number of whole pixels, so that nothing flickers. 2000 lines: 69 ms once, then 0.05 ms per picture.
- **Text node** (`text.2d`): several lines, all fonts of the system, fill, outline, shadow, **Reveal** by letters or words in several styles with adjustable overlap. Colors may exceed 1 (HDR). At the port **Track** a tracker takes the text along (**Match Move**) or removes the motion (**Stabilize**), also in perspective and without sampling twice.
- **Sharpness:** the GPU draws from distance fields. The same field is sharp at 720p as at 8K; size, color and animation do not typeset the text anew.
- **Measured:** typesetting a title with 27 different letters for the first time 13 ms, every further picture 6 µs.
- **Code:** `backend/Effects/Templates`: `StackTemplates` is the list, `GraphWriter` writes nodes, values and keys, one file per group. A new template is a function and a line in the table.

### Captions

- **Track:** the dock **Captions** (menu *Window*) keeps a list with in, out and text. In the timeline the captions lie in a strip below the ruler: click, move, drag at the ends (with snapping, **Alt** switches it off, **Escape** cancels), a double-click opens the text. Insert, ripple and a change of frame rate take them along, every change is an undo step.
- **Import:** `.srt`, `.vtt`, `.scc`, `.mcc`, `.ass`, subtitle streams from video files, and CEA-608 and CEA-708 from the pictures of a video (ATSC A/53). Reading runs on a thread of its own.
- **Look:** one style for all: font, size, bold, italic, color, outline, shadow, box, alignment, place (top, middle, bottom), margin and line length. They are drawn with the same text nodes as titles, in the viewer as in the export; composing a picture costs 0.02 ms.
- **Export:** burned in, as `.srt` or `.vtt` beside the file, or as a stream (`mov_text` in MP4 / MOV, SubRip in MKV) with a language tag. MXF carries no stream, there "stream" becomes an `.srt`.

### Timecode

**Settings → Timeline** sets the timecode of the first picture and, at 29.97 and 59.94 fps, whether drop frame (`;`) or non-drop (`:`) is counted. It is shown in the viewer, at the ruler and in the number fields of the timeline. MOV and MP4 get a `tmcd` track, MXF the timecode package, MKV an entry in the metadata. `TimecodeCount` (`backend/Time/TimeText`) is the one place that converts pictures to timecode and back.

### Selecting transitions and fades, dragging their length

- **Selecting:** a click on a transition (yellow window above the cut) or dragging a fade point selects the effect; it gets a bright frame. `Del` deletes it, the clip stays. Locked tracks accept no change to transitions. A click on the transition window does not move the clip.
- **Inspector**, section **Effect** (`App/Inspector/EdgeEffectPanel`): type (all 17 kinds; for fades also **To Black**), length in frames and in seconds with the maximum that still fits, **Alignment** (Center on Cut, Start at Cut, End at Cut), **Remove**. Wipe, Slide and Push show their controls: **Direction** (0–360°), for Wipe **Softness** and **Border** (0–500 px each) with **Border R/G/B** (working space, above 1 = HDR), for Slide and Push **Motion blur** (0–360° shutter). A double-click resets a value.
- **Dragging the length:** the edges of a transition can be dragged (cursor ↔). The window keeps its alignment to the cut. A tooltip shows the length live ("Push: 32 frames (1.33 s)"), the viewer shows the change at once.
- Interface: `TimelineWidget::selectEdgeEffect`, `edgeEffectState` (kind, length, maximum), `setEdgeEffect` (kind and length, limited to the maximum), `removeEdgeEffect`, `applyTimelineEffect`, `evaluateTimelineEffect`.

### The kinds of transition

A transition of d frames lies centered on the cut (`start = cut − ⌊d/2⌋`). The progress in the i-th frame is p = (i + 1) / (d + 1), so never entirely one clip at the edge. W is the width of the picture, rounding is ⌊x + ½⌋.

| Kind | Picture | Computation (kernel *Mix*) |
|---|---|---|
| Cross Dissolve | soft blend | old · (1 − p) + new · p, premultiplied |
| Dip to Black / Dip to White | through black or white | p < ½: old → color with 2p; otherwise color → new with 2p − 1 |
| Wipe | an edge travels across the picture (default: left to right) | behind the edge the new clip, before it the old; angle, soft edge and colored border selectable |
| Slide | the new clip slides over the old (default: from the right) | the new clip shifted over the old; angle and motion blur selectable |
| Push | the new clip pushes the old one out (default: to the left) | both shifted by the same way; angle and motion blur selectable |
| Dip to Color | through a color of your choice | like Dip to Black |
| Iris, Clock Wipe | a circle opens; a hand runs around the middle | mask with soft edge and border |
| Smooth Zoom, Whip Pan | camera move through the picture; a fast pan | both pictures blurred along the motion |
| Morph Cut | the picture travels from one clip into the other | optical flow in both directions; where it does not carry (occlusion, jumps too large) the kernel dissolves instead of distorting |
| 3D Camera Push-Through | the camera moves through the old picture into the new | both pictures as planes in the room (`push3d`), with blur along the move |
| Split | the picture parts and reveals the next clip | two halves move apart |
| Lens Blur | out of focus, change, sharp again | dissolve with a defocus that keeps the light |
| Light Leak, Film Burn, RGB Glitch | light falls on the film; it melts; the signal breaks | noise fields from fixed seeds, every picture repeatable |
| Fade In / Fade Out, *To Black* | out of or into black, on the clip | overlay black with opacity 1 − k/d (k frames since the start of the clip or to its end) |
| Fade In / Fade Out, any other kind | transition between the clip and the **track below** | the same computation as above; if nothing lies below, the partner is transparent (black in the picture, see-through with alpha) |

A transition is saved at the incoming clip: `TimelineClip::transition` (`TransitionKind`, `backend/Effects/Composition/TransitionKind.h`) and `transitionFrames`; in the project `"transition"` (id) and `"transitionFrames"`. Older projects with `"dissolveFrames"` are read as a cross dissolve. Angle, softness, border and motion blur are in `TransitionShape` (`"transitionShape"`), only if they differ from the default; lengths are pixels of the timeline format and scale with the output. Fades are `fadeInFrames` / `fadeOutFrames` with their kind `fadeIn` / `fadeOut` (`TransitionStyle`). `TimelineModel::layersAt` returns main and partner clip, share, kind and which side comes in for every frame; viewer and export use the same function, the GPU computes exactly like the CPU reference `FrameComposition::mixReference`.

**Dissolving across tracks:** let two clips on different tracks overlap and give the upper one a fade whose type is not *To Black*. "Below" means the next track down in the timeline: Video 1 lies on top of the stack, unlike programs in which V2 lies above V1.

### Preview in the viewer

- **Picture area:** the viewer always shows the format of the timeline (`TimelineComposer::composeForViewer`), like the export. A clip with the same aspect ratio and square pixels is shown at its own resolution without a pass of its own; every other lies on the area in one pass. So nothing jumps with the first move.
- **Video partner:** if the second clip of a transition is a video, a decoder of its own decodes it (`App/Viewer/PartnerFrameSource`). Until the wanted frame is there, the last frame of this source stands; when a new one comes, the frame shown is composed anew. Still partners come straight from the media registry.
- **Up to date at once:** drop, changes in the Inspector and dragging the length compose the shown frame anew, also for paused video clips (which are not decoded again).

### Tests and test files

- `tests/Assets/Transitions/` contains our own test files: `clip_a.ppm` (64 × 36, left red, right green), `clip_b.ppm` (left blue, right yellow) and `transition_scenarios.json`. Every scenario names effect, clip, edge, length, optional preparing steps (`setup`), the expected window (`window`), the fade length (`fadeFrames`), an expected verdict (`verdict: blocked`) and measuring points (`frame`, `x`, `rgb`, read in row 10). A new scenario is an entry in this file.
- `timeline_widget_tests` (`testTransitionScenarios`) plays every scenario like a drop from the effects panel plus the length from the Inspector and compares the composed picture at every measuring point (tolerance 0.01): duration, place, direction, fade color, behavior before, at and after the cut, limits of length and conflicts (14 scenarios, 47 measuring points). The same test checks drag and drop on the canvas (allowed, blocked, refused beside the clips, preview at the cut), dragging a transition edge with its tooltip, `Ctrl+D`, the Inspector section (type, length, maximum, Remove), the fade points, the left panel with its categories and the room behind the last clip.
- `effect_catalog_tests` checks the rules (`testTransitionRules`: ids, conflicts, neighbor, minimum length, handles), every kind of transition in the CPU reference and the aspect ratio in the viewer (`testViewerKeepsAspect`: a portrait picture with an effect, in a transition with a 16:9 partner and without a partner picture).
- `vulkan_export_tests` compares every kind of transition in both directions on the GPU with the CPU reference (deviation below 10⁻⁶), plus free angles, soft edges, borders and motion blur.
- `transition_tests` checks the shapes in the CPU reference and the fades onto the track below, `export_pipeline_tests` such a fade in the finished file.
- `video_decoder_tests` checks the partner decoder of the viewer with a generated clip: first frame, following to a new position, no frames of another source.
