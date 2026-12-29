## Architecture of video playback

### Overview

```text
AudioStreamWorker (decode thread) ── fills AudioStream rings (one per clip)
   │  read lock-free
   ▼
AudioMixer (QAudioSink, pull mode, output thread of its own) ── played samples = master clock
   │  PlaybackClock::positionUs()   (TimelineAudioClock)
   ▼
TimelineWidget (playhead = frame of the timeline rate at the clock position, exact as a fraction)
   │  previewVideoAt(path, SourceFrameRequest{source frame, source rate, exact source time}, playing)
   ▼
MainWindow ── original or proxy (ProxyMedia::decodePath)
   └─> VideoPreview ──> FFmpegVideoDecoder (QThread; hardware, otherwise software)
                         FrameMemory → VulkanHostFramePool (host memory the GPU can read)
                         │
                         ▼  VideoFrameDescriptor (immutable, shared_ptr)
                     ImageViewer (per viewport)
                         ├─ GPU:  VulkanVideoViewer ── request(frame) ──┐
                         │                                              ▼
                         │   VulkanFrameUploader (one worker thread, process-wide)
                         │     zero-copy binding or copy into the staging ring (3 slots)
                         │     compute: YUV (8 bit / planar 10–16 bit, 4:2:x / 4:4:4, alpha)
                         │              or packed RGBA (stills)
                         │              → GpuVideoFrame RGBA8/16F/32F, not clamped (upload queue)
                         │     effects: stage 0 + compute passes (working_effects.comp)
                         │     cache: one descriptor = one conversion for all viewports
                         │                                              │ GpuVideoFrame
                         │   VulkanVideoWindow (per viewport, swapchain of its own) ◄┘
                         │     fragment: picture → shaper+LUT (→ working space, dropped after effects)
                         │               → shaper+LUT (→ display/view) → channel view → present
                         └─ CPU:  CpuVideoFrameRenderer → OCIO on the CPU → channel view → QPainter

VulkanContext: one QVulkanInstance, one VkDevice, graphics and upload queue (locked)

ColorManagement (OpenColorIO): input → working space → [effects] → display/view | target color space
   ├─ apply()                  → stills, CPU video frames (both stages in one processor)
   ├─ toWorking() / toOutput() → export (float, not clamped until quantization)
   └─ bakePipeline()           → ColorPipelineLuts (2 × 65³ with shaper)
                                 → VulkanVideoSettings::setColorPipeline()
```

### Decoding

One path for all codecs and for viewer, source monitor, trim preview and export (`backend/Viewer/Decode`):

| Class | Task |
|---|---|
| `FFmpegVideoDecoder` | decoder thread: newest request first, strategy by speed, up to 4 open sessions |
| `VideoStreamDecoder` | one file: frame-accurate seek (keyframe before, then up to the exact time stamp), hardware or software |
| `HardwareDecoding` | one device per process: NVDEC or D3D11VA, VideoToolbox, VA-API |
| `FrameMemory` | frames in the `VulkanHostFramePool` (software through `get_buffer2`, hardware by transfer) |
| `DecodedFrameQueue` | decoding ahead: at most 8 frames / 256 MiB, with a large memory budget up to 1 GiB (8 frames in 8K too) |
| `GopCache` | decoded pictures around the playhead: 768 MiB, with a scratch drive a whole GOP (64 pictures, [Memory](#memory-ram-budget-and-scratch-drive)) |
| `VideoPreview` | GUI side: drops outdated and late pictures |

- **Strategy by speed:**
  - *Pause and scrubbing:* the pictures of the current GOP stay in the cache and are completed when idle. Moving inside the GOP is only a lookup (measured 0.02–0.04 ms).
  - *Forwards up to 2×:* the thread decodes ahead into the limited queue. If it is full, it waits.
  - *Backwards up to 2×:* GOP by GOP ahead of the playhead, every picture is shown.
  - *Faster:* the exact picture as long as it costs at most 25 ms, otherwise only the keyframe before it.
- **No waiting in the GUI thread:** a new request replaces the old one. Decoding ahead yields after at most one picture.
- **Cuts:** `TimelineWidget::upcomingVideo()` reports a cut one second before; `prepareSource()` opens the file and decodes the first picture beforehand.
- **Fallback:** if the hardware refuses a stream, the software takes over at the first picture. Callers notice nothing of it.
- **Format:** the picture stays as the decoder delivers it (NV12, P010, planar 8–16 bit, 4:2:0 to 4:4:4, alpha). It is unpacked only in the conversion shader and identically in the `CpuVideoFrameRenderer`, with the matrix of the stream (BT.601 / BT.709 / BT.2020). Only unknown layouts run through swscale into the nearest planar one.
- **Measured** (RTX 5080, UHD HEVC): opening 32 ms, seek 40 pictures deep into the GOP 83 ms, playback 2.0 ms per picture.

### Proxies and playback resolution

- **Auto** (default) above every viewer itself chooses between Full, Half and Quarter before every request for a picture and shows what holds just now ("Auto (Half)"). A still picture or one enlarged beyond 100 % is complete again at once.

  | Change | Condition |
  |---|---|
  | at once to Half | more pixels than two 8K pictures, more than four videos from 4K on, more than 70 % of the RAM budget, or the pictures come more than 15 % too late on average over 12 pictures (the two longest gaps do not count, a jump or a start is no load) |
  | at once to Quarter | more than 85 % load (share of four 8K pictures or of the RAM budget, the higher counts); with late pictures one step after the other |
  | one step up | 15 pictures in a row below 50 % load and proven to be on time (counting starts only when pictures of the new size have been measured); if the step does not hold, this number doubles up to 480 |

  Counted are the videos a picture really decodes: the clip shown, the partner of a transition and media nodes. Hidden tracks cost nothing and do not count. The caches of the decoders belong to the RAM budget too.

  Measured in the main window with 8K HEVC (8192 × 4320, RTX 5080): one stream with 24 or 60 fps and two with 60 fps stay on Full. Three streams go to Half (after a cut to Quarter for a time), four to Quarter; up to 3 s after their end Full holds again. On a pause the display changes to Full at once, the complete picture follows after 0.6–1.0 s. On a change during playback the decoder waits at most about 40 ms for a picture, at prepared cuts below 5 ms. With one stream cuts show no gap; with three or four 8K streams at once single gaps of 0.2 to 0.8 s occur around cuts and changes.
- **Full / Half / Quarter** above every viewer: conversion and all effects compute on 1/4 or 1/16 of the pixels. Size, overlays and tools keep their coordinates (`previewScale`). Measured in UHD, blur and glow together: 0.86 ms at Full, 0.30 ms at Half, 0.11 ms at Quarter; about 2 ms for upload and conversion come on top.
- **Decoding smaller with large material:** at Half and Quarter NVDEC scales videos above 4096 × 2304 (H.264, HEVC, AV1) already while decoding; only the small picture leaves the GPU (`VideoStreamDecoder::Options::scale`). Measured with 8K HEVC: 49.8 / 12.4 / 3.1 MB per picture at Full / Half / Quarter, seek 390 / 130 / 75 ms, playback 20–25 / 6 / 8 ms per picture. During playback a second decoder opens the new size in the background while the old one plays on; they are swapped as soon as it has caught up. For this moment both take video memory. In the same way the first picture of a cut arises 1 s before it, without holding up the running clip; a clip that was only split does not need that, there the same decoder runs on. A change discards only what would really be decoded differently afterwards; smaller videos keep their pictures decoded ahead. Other decoders, other GPUs, variable frame rates and smaller videos decode fully and are shrunk afterwards as before. FFmpeg cannot decode ProRes at a reduced size; the proxies are there for that. RED and BRAW SDKs are not connected.
- **Proxies:** media bin → right-click → **Generate Proxies** writes intra copies of half the size (ProRes 422 Proxy, with alpha ProRes 4444, or DNxHR LB) to `.proxies/` beside the original, one file after the other on a thread of low priority. Every picture keeps its exact time. A file appears under its name only when it is finished.
- **View → Use Proxies** switches. Clips, bin and project always name the original; only the decoders of the viewers ask `ProxyMedia::decodePath()`. Export and analyses never read proxies. A proxy older than its original does not count.
- **Measured:** UHD to ProRes 422 Proxy 10–13 ms per picture, to DNxHR LB 4–5 ms.

### Memory: RAM budget and scratch drive

An 8K picture takes 50 to 200 MB decoded, 512 MB in 32-bit float. So `backend/Memory` gives the large caches **one** common budget:

| Tier | Content | Limit |
|---|---|---|
| VRAM | working pictures of the effects, 3D render cache, particles and liquids | free device memory; above that [the graph computes in tiles](#large-pictures-in-tiles) |
| RAM | decoded pictures (GOP cache, readable by the GPU), mattes and clean plates, particles | share of the free RAM, default 60 %; followed every second when other programs take or free memory |
| Scratch drive | what of that was not used for the longest time | default 64 GB, a tenth of the drive stays free |

- **Paging out:** from 75 % of the budget on a background thread writes away the blocks unused for the longest time until 60 % is reached. What someone is holding stays.
- **No waiting:** state and readers of a block are one atomic word. `tryAcquire()` locks nothing and never waits (measured 0.2 µs in the median, 99 % below 3 µs, four threads under load); if the block is missing it is loaded. Only worker threads use the waiting `acquire()`.
- **Loading ahead:** when the playhead moves, the GOP cache fetches back the next 6 pictures in the running direction before they are needed.
- **File:** past the cache of the operating system (Windows: `FILE_FLAG_NO_BUFFERING`, overlapped, completion port), aligned to 4 KB, in pieces of 8 MB. It disappears with the program, after a crash too.
- **Compression:** zstd level 1 on several threads, but only if the drive writes slower than 3 GB/s and at least 15 % are saved.
- **Errors:** if a write fails, the block stays in RAM and is written again at another place after a short pause. Every block carries a checksum; if it does not come back or comes back changed, it is read up to six times. Only after nine failures in a row (about 5 s) the drive counts as failed, every 30 s a new attempt follows. Bake files too are written up to four times before a bake stops.
- **Chunks:** states of simulations (smoke, fire, water, sand, cloth) are divided into pieces, a grid between its layers. The manager decides the size: a thirty-second of the budget, at most 64 MB. If memory is short it halves it (down to 2 MB) and divides the state anew; after 20 s without a shortage it grows again. There are at most some hundred pieces, because a driver allows only a few thousand blocks of memory.
- **Out of memory:** if no RAM is free when loading back, the block waits on the drive (up to a minute) instead of counting as lost. Free is what Windows can still promise (RAM and page file up to its largest size), not only free RAM. If the graphics card refuses a buffer it lies in RAM, and the other way round.
- **Setting:** *Edit → Settings → Memory*, there also the RAM of the caches during an export (default 3 GB) and how often it saves a section (2 min). The share of RAM holds at once, changes to the scratch drive from the next start on. The values belong to the computer, not to the project.
- **Deliberately not in the budget:** 3D renders stay in VRAM (rendering anew is faster than reading back). Proxies and waveform peaks are small or files already.
- **Measured** (reference computer: RTX 5080, Ryzen 7 9800X3D, 32 GB of RAM): writing 1.3 GB/s, reading 3.3 GB/s. 48 pictures of 12 MB in 120 MB of RAM, run through backwards: 0.4–5 ms per picture on average, at most 43 ms. If the GPU decodes faster than the drive writes and the RAM budget is full, the GOP cache gives up the pictures farthest away.

### A scene that does not fit on the card

Before a simulation computes, the renderer frees what it can get again as soon as things get tight: shadow maps, lists of transparent layers, meshes and textures (they stay in RAM or on the scratch drive). Fields of a simulation that slip into shared memory otherwise compute about a hundred times slower. Textures usually take the most room: 4096 × 4096 pixels are 85 MB, a model with 66 of them 5.6 GB. If the viewer or the export reports that the card works on one step for a long time, smaller textures are the first thing to try.

### Many simulations in one picture

If more than four simulations together take more than a quarter of the free GPU memory, those unused for the longest time leave the GPU. If one of them is still needed, its last step lies in RAM or on the scratch drive, and the next picture goes on computing exactly there instead of from the start. Rigid bodies remember their steps in the same way as long as pictures ask for them. `QT_LOGGING_RULES="fx.simulation.states.debug=true;fx.pathtracer.debug=true;fx.scene.renderer.debug=true"` logs how many steps every simulation computes and what path tracer and rasterizer need time for (on Windows together with `QT_FORCE_STDERR_LOGGING=1`).

### Smoke with particles in it

The rasterizer goes through the smoke only once per pixel, even if every one of its samples ends somewhere else, at fine ash, sparks or edges for instance. Every sample gets exactly what came together up to its end (`smokeTo()` in `scene3d_resolve.frag`). Before, the smoke ran from the front for every sample in such pixels. In a 4K picture with 24 moments, dense smoke and ash the pass takes 35 s instead of 61 s that way.

### Crash of the graphics driver

Windows restarts a driver that hangs or crashes. All Vulkan and CUDA devices are lost then, the program, its RAM and its files are not. Yosu goes on working:

- **Recognizing:** every submit and every wait for the GPU runs through `VulkanContext`. The first that sees the loss reports it once to `DriverGuard` and looks for the cause: the last submits with their time, a submit above 1.5 s (a hang), memory refused shortly before and, where the driver knows `VK_EXT_device_fault`, its own information. Everything is in the log.
- **Never waiting forever:** whoever waits for the GPU asks every 2 s whether the device still exists. If memory is refused, Yosu asks that at once.
- **CPU:** the viewers show 2D pictures through the CPU at once. 3D scenes and simulations need the GPU and wait.
- **New device:** after 1 s, twice as long with every further crash, a new device arises beside the old one. Decoders, picture memory, viewers and renderers move over.
- **Computing nothing twice:** simulations go on from the last state that lies in RAM or on the scratch drive (one every 12 steps), finished path tracing pictures stay. That also holds when only memory was missing.
- **Less at once:** for ten minutes every crash halves the steps of the path tracer and the picture cache of the 3D scenes; simulations compute one step per submit. When memory is short the chunks get smaller too.
- **Export:** it waits for the driver and goes on after the last finished section. If half the attempts are used up, the CPU composes the pictures.
- **Giving up:** after *Try at most* attempts Yosu stops and warns with the cause; *Try Again* starts over. You restart a running video output (SDI, NDI) yourself afterwards.
- **Tested** with a simulated loss (`driver_crash_tests`), not with a real crash of the driver.

### Large pictures in tiles

If the VRAM is not enough for the intermediate pictures of an effect graph, `CompositionPlan` divides the picture (2 × 1 to 8 × 8 tiles). Every tile also computes the margin its kernels need; the result is bit-identical to the whole picture. Nodes that must see the whole picture are computed once and kept.

| 8K DCI, RGBA32F | in one piece | in tiles | extra work |
|---|---|---|---|
| 20 nodes | 6.1 GB | 3.8 GB | 5 % |
| 50 nodes | 14.0 GB | 3.7 GB | 123 % (0.36 s per picture, RTX 5080) |

### Frame descriptor

`VideoFrameDescriptor` is the contract between decoder and display and contains no Vulkan types itself. It contains:

- **Picture data:** plane data or external planes with strides and offsets.
- **`planeBlock`:** set if the planes lie in allocator memory (zero-copy).
- **Layout `PlanarYuv16`:** planar YUV with `sampleBits` (10/12/16), chroma subsampling `chromaShiftX/Y` (4:2:2 = 1/0, 4:4:4 = 0/0) and an optional alpha plane. `Yuv422p10le` is only an alias for 4:2:2 with 10 bit.
- **Layout `PackedRgba`:** packed RGBA rows with straight alpha, `sampleBits` 8, 16 or 32 (float). That is how stills and Qt frames without a YUV layout reach the GPU (`VideoFrameDescriptor::fromImage`).
- **`alphaPlane`/`aOffset`:** optional alpha plane in full resolution and full range. It is uploaded to the GPU too and read by the CPU renderer.
- **Color and format:** pixel layout, color space, range, rotation.
- **`sequence`:** running number of the decoder.
- **`ptsUs`:** presentation time stamp in microseconds relative to the start of the stream; -1 if unknown. The basis for comparing with a playback or audio clock.

All viewports in the mode "Follow" get the same immutable descriptor. The uploader recognizes it by its identity and converts it exactly once; "Hold Current Frame" keeps it and uploads nothing again.

### Display

The GPU display is separated into four building blocks with narrow interfaces:

| Block | Task | Interface |
|---|---|---|
| `VulkanContext` | The one `QVulkanInstance` and the one `VkDevice` of the process. Prefers a discrete GPU. If the queue family has two queues, uploads run on the second. | `shared()`, `submit(Queue, …)`, `present()`; both queues are locked inside |
| `VulkanFrameUploader` | Upload worker: staging ring, YUV conversion, color pipeline LUTs, cache | `request(requester, frame, ready)` → `GpuVideoFrame` |
| `VulkanVideoWindow` | One viewport: swapchain of its own, display, split picture (trim preview, both halves in one pass), channel view, `grab()` (whole window, tests), `grabPicture()` (only the picture, small, for scopes and stills) | `showFrame(GpuVideoFrame)`, `showSplitFrame(side, …)`, `setChannelView()`, `grabPicture(maxWidth)` |
| `VulkanVideoViewer` | Widget shell, CPU fallback, init timeout | `setVideoFrame(descriptor)` |

- **Alpha:** all frames carry straight alpha. Where a picture leaves without alpha (viewer in the view RGB, video output, scopes, opaque export), it lies over black, multiplied in the working color space (`Shaders/Signal/picture.glsl`, in the export `video_export.comp`). Filtering runs between premultiplied neighbors, so that no color from transparent pixels gets into the edge. The views R, G and B show the stored values; the Node Viewer shows a mask as its coverage.
- **Why no `QVulkanWindow`:** `QVulkanWindow` always makes a `VkDevice` of its own and cannot be given another. So every viewport had an instance and a device of its own and uploaded the same frame again. `VulkanVideoWindow` is a plain `QWindow` (`VulkanSurface`) with a swapchain of its own on the shared device. It uploads and converts nothing itself.
- **Upload worker:** `VulkanFrameUploader` runs in a thread of its own. The GUI thread only hands over the descriptor; copy, flush, conversion and submit run in the worker.
  - **Staging ring:** three slots with a persistently mapped buffer, command buffer, descriptor set and fence each. While the GPU converts a frame, the worker already prepares the next. Buffers grow only when needed.
  - **Zero-copy:** if a planar 16-bit frame lies in a block of the `VulkanHostFramePool` (see [Decoding](#decoding)), the worker binds this buffer directly; the shader reads the planes in place through `yOffset/uOffset/vOffset/aOffset`. That is measured in `Statistics::zeroCopyUploads` and `copiedBytes`.
  - **Conversion:** a compute shader turns YUV into a device-local image (`GpuVideoFrame`, afterwards `SHADER_READ_ONLY_OPTIMAL`). `yuv_planar16_to_rgba.comp` reads 10/12/16 bit, the chroma in its native resolution (4:4:4 is not subsampled) and the alpha plane; `video_convert.comp` the 8-bit layouts. Neither clamps: in the float precisions super whites (Y > 940) and values outside the gamut are kept, only an RGBA8 target saturates when writing. Finished pictures are published only when their fence has signaled. Pictures come from a pool and return as soon as no viewport shows them any more.
  - **One frame, one upload:** if several viewports ask for the same descriptor, they join the running job or get the finished picture from the cache (16 entries, weak references). All then show the same `VkImage`.
  - **Latest wins:** a new request of a viewport replaces its own that has not started yet. The viewer discards results of older requests.
  - **Working precision:** the format of the intermediate picture follows the bit depth of the timeline: 8 bit → `R8G8B8A8_UNORM`, 10 bit and 16 bit half → `R16G16B16A16_SFLOAT`, 12 bit and 32 bit float → `R32G32B32A32_SFLOAT`. 12 bit needs 32 bit float, because half float has only 11 bits of mantissa. The compute shaders are compiled in three variants for that (`-DFX_IMAGE_FORMAT=rgba8|rgba16f|rgba32f`). `VulkanVideoSettings::setWorkingPrecision()` holds process-wide; the worker changes before its next conversion. If the device does not support a format, it falls back to the next lower precision; without linear filtering for 32-bit float it samples with nearest.
  - **Color pipeline LUTs:** `VulkanVideoSettings::setColorPipeline()` holds process-wide. The worker loads both stages into a new `GpuColorPipeline` (`VulkanColorLut`: one RGBA16F 3D image of size n × n × 2n, stage 0 in the lower, stage 1 in the upper half of the depth; plus sampler and staging buffer) and swaps it atomically. Running frames keep their old LUTs until the GPU is done. An identity stage is skipped (mode `bypass`), so neither sampled nor clamped.
- **VulkanVideoWindow:** two frames in flight, each with fence and acquire semaphore, and a render semaphore per swapchain image. It presents with MAILBOX, where that does not exist with FIFO (VSync). `video_viewer.frag` samples the `GpuVideoFrame` and sends it through stage 0 (input → working space) and stage 1 (working space → display/view), see [Color management](#color-management-opencolorio). Frames the upload worker has already computed with effects are in the working space (`GpuVideoFrame::workingSpace()`); for them stage 0 is skipped. Shaper parameters and channel view come as push constants (64 bytes). The sampler coordinates always lie on texel centers inside one half of the depth; so the stages do not bleed into each other.
- **Channel view:** **View → Channels** switches all viewports to **RGB**, **Alpha**, **Red**, **Green** or **Blue** (`Alt+1` … `Alt+5`) and shows transparency over a gray **checkerboard** (cells of 8 px). That is purely display: media, effects and export stay untouched. GPU shader and CPU viewer (`renderChannelView()`) follow the same rules, alpha is unassociated (straight). Every viewport holds picture and LUT of its last submit until its fence signals. On a change of size or `OUT_OF_DATE` the swapchain is built anew, and before the surface is destroyed (change of dock) the window frees it.
- **Visibility:** `ImageViewer` shows and hides the native Vulkan window only when the state "GPU frame active" really changes. So loading and scrubbing do not change the visibility: while scrubbing the last GPU frame stays until the new one is there.
- **Fallback:** if the window is not valid 10 s after the first expose, the viewer changes to the CPU path and logs `VULKAN VIEWER FALLBACK`. If the window becomes valid later after all, it returns to the GPU. Errors from upload or display (shader, memory) stay for good.
- **CpuVideoFrameRenderer** is the CPU fallback for the display and is also used in the export. It computes per pixel, scalar and in one thread. It is not meant for 4K playback in real time. For deep exports it delivers planar 16-bit sources as unclamped RGBA32F instead of RGBA8, with full chroma and alpha.

### Playback clock and A/V synchronization

Audio is the master clock. The picture follows the sound, not the other way round.

- **Audio mixer:** `AudioMixer` (`src/backend/Audio/Playback`) mixes all clips of the audio tracks into a single `QAudioSink` stream in pull mode. The output format is 48 kHz float, stereo or, with a 5.1/7.1 project on a device set up to match, discrete if the device supports it, otherwise Int16 or the preferred format of the device.
  - **Sources:** every clip is streamed. `AudioSourceReader` (`backend/Audio/Decode`, FFmpeg + swresample) delivers float at the rate of the mixer: mono and stereo as two channels, multichannel sound on surround tracks with all channels. With it `AudioStreamWorker` fills a ring buffer of 2 s per clip on a decode thread (`AudioStream`, `backend/Audio/Stream`), addressed by source frame. Only clips in the window [playhead − 0.5 s, playhead + 3 s] have a stream; the GUI thread moves the window along every 100 ms during playback. `start()` waits at most 150 ms until every clip sounding there has buffered 100 ms, and then starts in any case. There is no memory limit per source.
  - **Time axis of the source:** sample 0 is the first video frame of the file (otherwise the first audio sample). A later start of the sound (phone recordings) is kept as silence before it, so that picture and sound stay in sync. Mono lies on both channels at full loudness; multichannel sound is mixed down for stereo tracks and stays separate on surround tracks. The import reads the length of pure audio files at once through FFmpeg (`AudioFileDecoder::probe`).
  - **Seek, scrub and cut:** a seek resets the streams by an epoch counter. The reader jumps 100 ms before the target (pre-roll) and decodes through to the target; the grid of the resampler is aligned, so that for AAC, PCM, ALAC and WAV a seek delivers exactly the same samples as reading through, also with 44.1 → 48 kHz (AC-3 up to 1e-3 because of dither, MKV to ±1 ms). If the mixer reads behind the buffer or more than 0.5 s before it (a jump), the stream repositions itself. A seek is ready again after about 1.5 ms.
  - **Underrun:** if a stream does not have the frames yet, its clip stays silent for exactly these frames. The sample counter and with it the clock run on unchanged, the clip stays in sync; a delivered sample is never shifted.
  - **Threads:** file I/O and decoding run only in the decode worker. The audio thread takes no lock, does not access files and does not allocate. The `QAudioSink` lives on a thread of its own ("FX audio output", TimeCritical), because Qt calls `readData()` in pull mode on the thread of the sink; so a blocked GUI thread does not stop the output (tested: blocked for 300 ms, no underrun). The audio thread wakes the worker lock-free through `WakeSignal` (an atomic flag plus an event of the operating system) when a ring falls below half or a jump comes.
  - **Waveform:** `AudioPeakCache` streams every source once on a worker and stores the largest swing per 256 samples at 48 kHz (about 22 KB for 30 s) in RAM (at most 64 MiB, those unused for the longest time drop out first). An entry holds as long as size and time of change of the file are the same, otherwise it is analyzed anew. Per visible pixel column of an audio clip the timeline draws the largest peak of the source samples below this column (`AudioPeaks::peakBetween`), with the in point; the resolution follows the zoom.
  - **Mixing:** clip positions in frames are converted exactly to samples (`frame × den / num × sample rate`, computed as a fraction and rounded to whole samples only at the end; at 23.976 fps frame 24000 is exactly sample 48,048,000). Overlapping clips are added; then come master fader, LFE filter and limiter, last the monitor volume and the limit to ±1. The audio thread gets schedule, channel strips, positions and streams as an immutable copy through an atomic pointer, without a mutex; the GUI thread frees an old copy only when the audio thread no longer reads it (hazard pointer).
- **Clock:** `positionUs() = start position + played samples / rate`.
  - **Played samples:** with `processedUSecs()` Qt delivers the samples handed to the device. They run ahead of the speaker by the device buffer, measured about 35–40 ms under WASAPI. The mixer measures this lead in the first 300 ms after the first delivery (handed over minus time passed; `DeviceLatencyEstimator`) and subtracts it afterwards. From then on the clock follows the beat of the sound card.
  - **Levels at the same time as the sound:** mixing runs ahead by the device buffer (80 ms and more). So the audio thread writes the levels of every block with the number of its first sample into a lock-free ring (`AudioMixer::Measured`). `takeLevels()` hands out only what could already be heard by the clock; what was still in the buffer at the stop expires. So levels of an old channel layout never land on a speaker of the new one.
  - **Measuring anew:** the latency is measured anew with every change of the output. That holds for a change of device (`QMediaDevices::audioOutputsChanged`, for instance when plugging in headphones, connecting Bluetooth or changing the default device) and for a reset of the `QAudioSink` (a grave error, e.g. when the Bluetooth profile changes). The mixer then opens the sink anew on the current default device and goes on with the clock at the former position, monotonically. If the new device does not support the format and the sample rate changes, it builds the streams anew at the new rate at the same position. After an underrun (Idle → Active) it measures anew too. The upper limit is 400 ms, because Bluetooth reports up to about 300 ms.
  - **Between the reports:** the device reports in periods of about 10 ms. Between them the clock is extrapolated with the wall clock by at most 40 ms, never beyond the samples delivered. It is monotonic.
  - **Start and fallback:** until the device asks for the first samples a wall clock runs; then the playhead stops briefly until the sound has caught up. Without an audio device, if two attempts to open the sink anew fail, or if no samples were asked for after 1.5 s, the mixer falls back to a monotonic wall clock and reports that in the status bar. An underrun does not count as an error; before, a short dropout already switched to the wall clock.
- **Shuttle and scrubbing:** at every other speed than 1× `ShuttleAudio` plays. A worker mixes the sound in blocks around the playhead (the same mix as in the export), the audio thread plays them through the `GrainStretcher`. Both exchange blocks over two lock-free queues; there are at most 32 blocks (about 4 MB). If one is missing it is silent for a moment, there is never any waiting. A grain costs about 70 µs per 25 ms of sound.
- **Playhead:** `TimelineWidget` asks the installed `PlaybackClock` (`TimelineAudioClock` → `AudioMixer`; without a mixer `WallPlaybackClock`) and sets the playhead to the timeline frame that contains the clock position (`FrameRate::frameAt`, exact). The start of the clock rounds the start time of the frame up, so that `usToFrame(frameToUs(n)) == n` holds for every rate. A `PreciseTimer` with an interval of 10 ms only samples the clock, it does not decide the frame rate.
  - Late or missed timer ticks do not add up to a drift. The playhead then skips frames.
  - If the playhead is moved from outside during playback (a click in the ruler, a frame step), the clock starts anew at the new position; the mixer plays from there.
- **Video:** with every new playhead frame `TimelineWidget::sourceFrameRequest()` maps the point in time exactly into the source (see [Time model](#time-model)) and asks the decoder for the start time of this source frame.
  - The **generation counter** rises only with real jumps: scrubbing, seek, change of source. Running forwards continuously by up to a second (in source frames) per step does not count as a jump.
  - So frames still being decoded stay valid. Frames of an outdated generation are dropped.
- **Presenting against the clock:** `TimelineWidget::videoSourceClockUs()` converts the master clock into the source time of the clip. `VideoPreview` compares `ptsUs` of every picture with it: if it lies more than two source frames back and a newer one is on the way, it is dropped. After 250 ms without a picture a late one appears too.
- The sound of video files is delivered by the linked audio clips of the timeline through the mixer.

### Time model

In the path of editing, playback and export time is never stored as a `double` or a rounded millisecond. `src/backend/Time` is pure C++ without Qt and so can also be used in the model test.

| Type | Meaning |
|---|---|
| `RationalTime {num, den}` | exact time in seconds as a reduced fraction (128-bit intermediate values). Rounding only explicitly: `floorScaled`, `roundScaled`, `toMicroseconds` |
| `FrameRate {num, den}` | rate as a fraction: 24000/1001, 25/1, 30000/1001 … `timeOfFrame(n)`, `frameAt(t)` (floor), `nearestFrame(t)`, `rescaleFrames()` |
| `FrameRateConversion` | rule for a different source rate: `Hold`, `Nearest`, `Blend` |
| `mapToSourceFrame(t, rate, conversion, count)` | maps an exact source time to source frame(s): `frame`, `nextFrame`, `blend` weight, exact `frameTime` |

- **Time base of the timeline:** `TimelineModel::frameRate()` can be set (presets 23.976 / 24 / 25 / 29.97 / 30 / 48 / 50 / 59.94 / 60 fps) and is saved in the project. All clip positions are frames of this rate. `setFrameRate()` scales clips, playhead and in/out to the nearest frame of the new rate; common clip borders stay common, the source time below a clip stays the same.
- **Clip source:** every `TimelineClip` carries `sourceRate` (time base of the source, e.g. 30000/1001) and `sourceFrameCount` (length in source frames). `VideoProbe::read()` reads both exactly from the container (`avg_frame_rate`, `nb_frames` or duration × rate). The in point `sourceStartFrame` lies on the grid of the timeline and is therefore exact; the clip length on the timeline is the exact source length, rounded up to whole timeline frames.
- **Mapping:** source time = `timelineRate.timeOfFrame(sourceStartFrame + playhead − startFrame)`. From that follows the source frame through `mapToSourceFrame`. Examples: a 23.976 fps source on a 24 fps timeline shows source frame 999 at frame 1000 (instead of a hit rounded to ms); 25p on 24p leaves out one source frame per second; 24p on 48p shows every frame twice.
- **Rules (Settings → Timeline → Other source rates):**
  - **Hold frame:** the source frame to be seen at that point in time (floor). Frames are repeated (slower source) or left out (faster source).
  - **Nearest frame:** the source frame nearest in time; repetitions and omissions lie symmetrically.
  - **Frame blending:** the two neighboring source frames, weighted by the position between them. The export mixes them (`CpuVideoFrameRenderer::blendFrames`, float with deep sources), the viewer shows the first of the two frames during playback. Motion-estimated frames between are made by the node Retime (see [Optical flow](effects.md#optical-flow-retiming-and-vectorblur)), not the Inspector.
- **Audio:** mixer and export convert frame borders exactly to samples; the export reads every sample singly (`output sample − clip start + in point`, through `OfflineMix`), not per video frame.
- **Export:** the encoder gets the rate as an exact time base (`time_base = den/num`), the stream rate is the fraction too (e.g. 24000/1001).
- **Display:** timecode `HH:MM:SS:FF` at the nominal rate, at 29.97 and 59.94 fps as drop frame `HH:MM:SS;FF` (`TimeText`), ruler marks per timecode second; beside it the rate.

### Color management (OpenColorIO)

- **Config:** `ColorManagement` (`src/backend/Color`) loads the config from `$OCIO` if it is set and valid, otherwise the `studio-config-latest` built into OCIO (ACES, 57 color spaces, 9 displays).
- **Chain:** media input → working color space (`ColorSpaceTransform`) → **composition** (per clip effects → grade → fades, then transition and timeline effects) → display/view (`DisplayViewTransform`, viewer) **or** target color space (`ColorSpaceTransform`, export). Processors are cached per combination and stage (`Complete`, `InputToWorking`, `WorkingToOutput`).
- **No clamping in the working space:** the working space is scene-linear and float (`RGBA32FPx4`). Values above 1 (highlights, super whites, HDR) and below 0 (outside the gamut) are kept at every stage. They are limited only where the target demands it: at the display/view transform itself and at the quantization into an integer output format.
- **Defaults:** input `sRGB - Texture`, working space = role `scene_linear` (ACEScg), default display of the config, view `Un-tone-mapped`. So sRGB media look unchanged after loading.
- **Precision:** at 8 bit the CPU processor computes with 8-bit buffers, at higher bit depths with 32-bit float. 16-bit pictures (export) are always computed in float and stay 16 bit.
- **One chain, three ways.** All use the same cached OCIO processors:
  - **Stills:** `ColorManagement::apply()` on the CPU (both stages in one processor; with an effect stack through `toWorking()` → effects → `toOutput()`). The result is cached per picture, so that playback over stills does not compute every frame anew.
  - **GPU video (viewer):** `ColorManagement::bakePipeline()` bakes **two** stages separately (`ColorPipelineLuts`): input → working space and working space → display/view, a 65³ grid each (`ColorLut3D`, pure data without a dependency on OCIO). `MainWindow` hands them to `VulkanVideoSettings::setColorPipeline()`; the upload worker uploads them once for all viewports, a paused frame is drawn anew at once. Identity stages are dropped; if the whole chain is the identity there is no LUT.
  - **CPU video frames** (formats without a GPU path, Vulkan fallback): `ImageViewer::setCpuFrameTransform()` applies the chain to every frame in 8 bit.
  - **Export:** `ColorManagement::gpuProgram()` fetches both stages as an OCIO GPU shader (`GpuShaderDesc`, language `GLSL_VK_4_6`) with uniforms and tables (`ColorGpuProgram`, pure data). The export renderer puts the code into `video_export.comp` and compiles it with glslang at run time, see [Export](#export).
- **Shaper:** every stage carries a shaper curve (`ColorLutShaper`) that maps its input into [0, 1] before the grid. Whether a stage reads a linear or an encoded space `ColorManagement::isLinear()` asks OCIO (`isColorSpaceLinear`).
  - **Scene-linear** (e.g. the working space stage from ACEScg): `log2`, 2⁻¹² to 2¹⁰, so 22 stops; the grid points lie evenly per stop. So the LUT covers values up to 1024, with the same relative accuracy in the shadows and in the highlights.
  - **Encoded** (e.g. sRGB or log input): linear over −0.125 to 1.5. Super whites and slight undershoots of an unclamped YUV conversion still fall into the grid that way.
  - The shader computes `shape → sample` per stage; the shaper is exact, the grid is interpolated trilinearly. Values outside the range of the shaper are held at its edge.
- **LUT in the viewer, OCIO shader in the export:** for the 8-bit display shaper + LUT are enough: measured, the chain deviates from the CPU result by less than 1/255 with the ACES 2.0 SDR view (`vulkan_viewer_tests`), and the shader stays compiled beforehand. For 10–16-bit exports that is not enough: even a 129³ grid with tetrahedral float interpolation deviates by up to 15.8 steps in 10 bit near the gamut boundary (ACES 2.0 gamut compression). The OCIO shader computes the transformations analytically and lies below 0.02 steps (`vulkan_export_tests`). It needs glslang at run time for that (about 50–180 ms per export, once).
- **Effects:** they sit between the two stages, in the working space, not clamped. Viewer and export compute them with the same compute shader (`working_effects.comp`) and the same parameters, see [Effects](effects.md#effects-gpu-compute).
- **Export:** the export computes input → working space → effects → composition (float) → output, on the GPU with the OCIO shader, without Vulkan on the CPU with `toWorking()` / `toOutput()`. The target is either the display/view transform of the viewer (default, "what the viewer shows") or any color space of the config (**Output color** in the export dialog), e.g. ACEScg or ACES2065-1 for a scene-linear master. Into a float target the range of values stays open; only the encoder quantizes.
- **Without OCIO:** test targets that link without OpenColorIO (`FX_WITH_OCIO` is missing) have a fixed list and the identity as transformation. The program itself needs it.

### Export

**File → Export → Export Video...** opens `VideoExportOptionsDialog`:

| Codec | Container | Bit depth | Chroma | Alpha | Encoder |
|---|---|---|---|---|---|
| H.264 | `.mp4`, `.mov` | 8 bit (fixed) | 4:2:0 | – | FFmpeg, High Profile, chosen at run time: `h264_nvenc` → `h264_amf` → `h264_qsv` → `h264_mf` → `libopenh264` (software) |
| HEVC (H.265) | `.mp4`, `.mov`, `.mkv` | 10 / 8 bit | 4:2:0 | – | FFmpeg, chosen at run time: `hevc_nvenc` → `hevc_amf` → `hevc_qsv` → `hevc_mf` (8 bit only) |
| AV1 | `.mp4`, `.mkv` | 10 / 8 bit | 4:2:0 | – | FFmpeg, chosen at run time: `av1_nvenc` → `av1_amf` → `av1_qsv` → `libsvtav1` (software) |
| Apple ProRes 422 Proxy, LT, 422, HQ | `.mov`, `.mxf` | 10 bit (fixed) | 4:2:2 | – | FFmpeg `prores_ks`, profiles `proxy`, `lt`, `standard`, `hq` |
| Apple ProRes 4444, 4444 XQ | `.mov`, `.mxf` | 12 bit (fixed) | 4:4:4 | 16 bit (`yuva444p10le`) | FFmpeg `prores_ks`, profiles `4444`, `4444xq` |
| Avid DNxHR LB, SQ, HQ | `.mov`, `.mxf` | 8 bit (fixed) | 4:2:2 | – | FFmpeg `dnxhd`, profiles `dnxhr_lb`, `dnxhr_sq`, `dnxhr_hq` |
| Avid DNxHR HQX, 444 | `.mov`, `.mxf` | 10 bit (fixed) | 4:2:2, 4:4:4 | – | FFmpeg `dnxhd`, profiles `dnxhr_hqx`, `dnxhr_444` |
| FFV1 (lossless) | `.mkv` | 8 / 10 / 12 / 16 bit | RGB 4:4:4 | like the bit depth (`bgra`, `gbrap10/12/16le`) | FFmpeg `ffv1`, level 3 |
| OpenEXR sequence | `.exr` | 32 bit float / 16 bit half | RGB 4:4:4 | like the bit depth, colors premultiplied | OpenEXR; ZIP, PIZ, DWAA or none |

- **OpenEXR sequence:** one file per picture, `name.1001.exr` upwards (or by a pattern of your own such as `name_####.exr`). The renderer writes RGBA32F, `ExrSequenceWriter` reads the rows where the GPU has put them; UHD needs about 45 ms per picture. Without a chosen output color space the working space is kept, there is no display transform then; the name of the color space is in every file. There is no sound with it. Before replacing existing files the dialog asks, after a cancel or an error the written ones are deleted.
- **All layers (*Layers*):** beside the picture every layer that arrives at Media Out goes into the file: those of the EXR sources, the `depth` of Render 3D and what a Shuffle makes, either one part per layer or everything in one. A layer is what the graph of the topmost clip passes on, at its place in the picture, without grade, transitions and timeline effects. All files of a sequence have the same layers; where a clip does not have one stands 0.
  - **Numbers stay numbers:** data layers (`depth`, `normal`, `position`, ids …) run past color transform, filter and alpha, are always written as 32 bit and never with DWAA and come back bit-exact, also under an alpha of 0 (Cryptomatte). If a clip lies scaled in the picture they are converted like the picture.
  - **Memory:** each part is written as soon as its layer is rendered. So the need does not grow with the number of layers: at 8K DCI 7.3 GB with five layers against 4.1 GB for the picture alone, at 1.4 to 1.9 s per picture. *All layers in one part* must hold all layers of a picture at once.
- **Locked bit depth:** with ProRes, DNxHR and H.264 the codec profile fixes bit depth and chroma subsampling. The dialog shows the value, locks the choice and names the reason. A bit depth of your own would contradict the profile or be rewritten silently.
  - The rule is not only in the UI: `ExportFormat::normalized()` always enforces the fixed bit depth and an allowed container.
  - `FFmpegVideoEncoder` derives pixel format, profile and color tags only from the normalized format. So a caller cannot smuggle in anything else.
- **ProRes 4444:** the stream carries 12 bit; FFmpeg's encoder takes 10-bit samples, however.
- **H.264, HEVC and AV1:** `FFmpegVideoEncoder::selectEncoder()` opens the candidates one after the other as a trial (1920 × 1080, P010 or `yuv420p10le` for 10 bit, NV12 or `yuv420p` for 8 bit) and takes the first that starts. Successful results are cached per codec and bit depth, failures are not (a driver that is busy or was just updated is asked again the next time).
  - Quality: constant quality instead of bit rate (NVENC `p6`/`hq`/`cq 19` with HEVC and `cq 24` with AV1, AMF CQP, Quick Sync `global_quality`, SVT-AV1 `crf 24`), GOP about 2 s. HEVC in MP4/MOV gets the tag `hvc1`, so that Apple players play it too.
  - If no encoder is found the codec is disabled in the dialog, and the tooltip names the reason. Below the choice of codec stands the chosen encoder, e.g. "Encoder: NVIDIA NVENC (hardware)".
  - With OpenH264 (BSD, Cisco) H.264 always has a software fallback. OpenH264 knows no constant quality; it gets 0.2 bits per pixel and frame as target rate (1080p24: about 10 Mbit/s) and drops no frames.
  - There is no software HEVC encoder: x265 is GPL, the project stays with LGPL. `hevc_mf` (Media Foundation) takes only NV12, so 8 bit. `av1_mf` is missing on purpose: in the test the AV1 MFT of NVIDIA ignored the picture size and wrote 1920 × 1088 instead of 512 × 288.
  - `FX_EXPORT_DISABLE_ENCODERS=hevc_nvenc,av1_nvenc,...` hides encoders, to get around a faulty driver or to test the fallbacks for instance. `FX_EXPORT_DIAG=1` prints the result of every trial opening.
- **Alpha channel:** the option **Alpha channel** exists only with ProRes 4444 and FFV1. With all other codecs it is locked, and the tooltip names the reason. Here too `ExportFormat::normalized()` enforces the rule: with codecs without alpha it discards the flag.
  - **Composition:** with alpha every frame begins as a transparent canvas (`emptyExportFrame`, ARGB32 or RGBA32F premultiplied). Bars from fitting and empty ranges of the timeline stay transparent instead of black. Source alpha is kept: with stills directly, with ProRes 4444 with alpha through the `alphaPlane` of the decoder, in full 4:4:4 chroma resolution and 12 bit.
  - **Encoder:** ProRes 4444 writes `yuva444p10le` with `alpha_bits 16`; decoders read that as `yuva444p12le`. FFV1 writes `bgra` (8 bit) or `gbrap10le`/`gbrap12le`/`gbrap16le`. Alpha is unassociated (straight); swscale computes from the pixels that are not premultiplied. Opaque formats discard alpha without premultiplying the color.
- **Resolution:** the default is the timeline resolution. You can choose the same fixed presets as in the timeline settings. The size stands beside it as text (e.g. "3840 × 2160 px"). If an older project has a size outside the presets it appears as an entry of its own, "Project (W × H)", and is kept.
- **Orientation:** **Landscape** puts the long side horizontally, **portrait** vertically, **square** takes the short side for both. So UHD becomes 2160 × 3840 or 2160 × 2160. If the aspect ratio differs from the source, the picture is fitted in and filled up with black bars (with alpha: transparent).
- **Saving in sections** (*Save in parts*, on by default, for all video formats): beside the file a folder `<file>.parts` arises with finished sections, one every few minutes or 2 to 99 of equal length. After a cancel, a crash or a power failure the same export goes on after the last finished one. At the end the pictures are joined without encoding them anew, the sound is encoded once in one piece, and only the finished file comes to its place.
  - After an error the export goes on by itself, with twice as many sections and half as much RAM for the caches. How often it tries at the same place is set under *Settings → Memory → After a failure* (1 to 99, default 5). After that a warning with the cause appears; the sections stay.
  - A key made of timeline, format and the files used (size, date) makes sure that sections of another state are discarded. A damaged section is computed anew with all that follow it.
  - While joining the drive briefly needs twice the space. Scripts: `yosu.render(..., in_parts=True, parts=0)`; without a window: `render_project <project> <file> [--alpha] [--parts n] [--memory GB] [--sound pcm24|aac|eac3|…] [--channels stereo]`; the sound goes into the file with all channels of the project mix (e.g. 5.1), with `--channels stereo` as a downmix.
- **Preparing the pictures:**
  - **Three stages at once** (`backend/Export/Pipeline/ExportPipeline`): one thread decodes picture N + 2, a second computes picture N + 1 on the GPU (up to three in flight), a third encodes picture N. Between them lie lock-free rings of fixed size; so the memory does not grow with the length, and the slowest stage sets the pace. The GUI thread only asks for the progress; cancel returns at once and leaves no file behind.
  - `TimelineFrameProducer` (stage 1) decodes the timeline frames through `VideoStreamDecoder`, the same decoder as the viewer.
  - **Time:** every output frame n lies at `timeOfFrame(n)` of the timeline rate; `mapToSourceFrame` determines the source frames with the rule that is set. With **Frame blending** both neighboring frames are decoded and mixed by weight.
  - **GPU (standard, every bit depth, with alpha):** `VulkanExportRenderer` on the shared device (`VulkanContext`), in stages over an RGBA32F working picture:
    1. **Source → working space:** YUV frames (NV12, P010, planar 8–16 bit) are converted on the GPU with the conversion shaders of the viewer (RGBA32F variant), in native chroma, with 10 bit and with alpha. Pictures (stills, blended frames, formats without a GPU layout) are uploaded in their own depth (RGBA8, RGBA16 or float) and unpacked in the shader. Then follows stage 1 (input → working space), not clamped.
    2. **Effects:** compute dispatches of their own (`VulkanEffectProcessor`, `working_effects.comp`) between pass 0/2 and pass 1, in ping-pong between the working picture and a scratch picture; if the result lies in the scratch picture a copy brings it back. The chain is built per output frame (`EffectStack::chain({frame, totalFrames})`), so that transitions and animated grain are right. There is no readback and no CPU effect path. The dialog reports "effects: GPU compute" (or "effects: CPU reference" without Vulkan).
    3. **Fitting → output:** area filter when shrinking (up to 34 taps per axis), bilinear when enlarging, premultiplied each time, so that transparent pixels do not bleed out. Bars are black, or transparent with alpha. Then follow stage 2 (working space → display/view or target color space) and the quantization to 8 bit, 16 bit or float. For an encoder `export_pack.comp` packs the picture straight into its pixel format (NV12, P010, planar 4:2:0 to 4:4:4, RGB). **NVENC** reads it from VRAM without a detour (CUDA import of the Vulkan memory); all other encoders, AMF and Quick Sync too, get it through a copy into cached host memory.
    - **Color stages:** the OCIO GPU shader (`ColorManagement::gpuProgram()`), put in at the mark `// FX_OCIO_SOURCE` in `video_export.comp` and compiled with glslang (`VulkanShaderCompiler`). `VulkanColorStages` loads uniforms and table textures (descriptor sets 1 and 2). If the shader cannot be compiled, the renderer takes baked 129³ LUTs, interpolated tetrahedrally in float. Which way ran is in the dialog at the end and in the log.
    - **Measured** (RTX 5080, UHD, 16 bit, ACES 2.0 view): about 11 ms per frame including upload and readback, against 2.3 s with OpenColorIO on the CPU.
    - **Throughput** (same computer, with Gaussian Blur, before → after): UHD HEVC → HEVC 10 bit 14 → 41 fps, UHD HEVC → ProRes 422 HQ 2.8 → 14.8 fps, UHD ProRes → H.264 16 → 50 fps, 8K HEVC → HEVC 10 bit 3.7 → 9.4 fps, 8K HEVC → ProRes 422 HQ 0.7 → 3.7 fps. To measure it yourself: `FX_EXPORT_BENCH=1` with `export_pipeline_tests`.
    - **Errors:** if the GPU refuses a picture when it is queued, the CPU computes it. If a 3D scene lacks memory, the 3D renderer frees everything, the caches get half as much RAM, and the picture is computed once more. If that does not help, an export in sections goes on by itself after the last finished one, otherwise it stops with a message. After a crash of the driver see [above](#crash-of-the-graphics-driver).
  - **CPU (without a Vulkan device):** source → `toWorking()` (float) → effects → composition on a float canvas → `toOutput()`, with exact OCIO. Planar 16-bit sources arrive losslessly and unclamped as RGBA32F.
- **Encoding:** `FFmpegVideoEncoder` writes all video codecs, H.264 too; `ExrSequenceWriter` writes EXR. Both fulfill the interface `VideoEncoder`. H.264 used to run through Qt Multimedia (`QMediaRecorder`), and with the FFmpeg backend that made **H.264 High 4:4:4 Predictive in 10 bit** (`yuv444p10le`). Most players, browsers and editing programs do not play that, and the colors were shifted as well (wrong range). Now it is High Profile 8 bit 4:2:0 with an exact time base; `export_format_tests` checks profile and pixel format. Audio is 48 kHz, in stereo (a surround project as an ITU downmix) or with the channels of the project; codecs and limits are under [Sound in the video export](audio.md#sound-in-the-video-export). AAC needs frames with exactly 1024 samples; `FFmpegAudioTrack` (shared with the audio export) collects the blocks and sends the shorter rest at the end.
  - Matrix, primaries and transfer curve follow the output color space (`VideoSignal`): BT.709, P3 or BT.2020 with gamma, PQ or HLG, in limited range. Stream and container carry the same tags, FFV1 is RGB full range.
  - Every video frame carries a duration. Without it the edit list of the MOV ended at the start of the last frame, and players left this frame out.

#### Check before the export

Between options and export `ExportCheck` runs on a thread of its own. If it finds nothing the window closes by itself. Otherwise there is a row per finding; a double-click jumps to the place.

| Finding | Level |
|---|---|
| Media are missing | error, the export does not start |
| A graph shows nothing because a needed input is open | warning with clip and node; `render_project` writes it to stderr |
| Simulation without a current bake | warning, **Bake the simulations first** is preselected |
| Gap in the picture | warning |
| Timecode runs beyond 24 hours, or an image sequence cannot carry it | warning |
| True peak above −1 dBTP | warning; the whole mix is measured unless a limiter or LUFS target keeps it below anyway |
| Subtitle too short to read or behind the end | warning |

An hour with 2000 cuts and 2000 subtitles is checked in less than 1 ms without sound.

### Diagnostic logging

The pipeline writes to these logging categories:

| Category | Content |
|---|---|
| `fx.video.viewer` | available Vulkan devices, chosen device, shared device and upload queue, swapchain size, result of the init check, `VULKAN VIEWER FALLBACK: <reason>` |
| `fx.video.prores` | on opening: resolution, codec tag, pixel format, decoder threads. After that every 48 requests: average and largest decode time (at the first frame: `Decoding into GPU-readable memory`) |
| `fx.video.upload` | every 240 conversions: zero-copy and copied uploads (MiB), requests shared by several viewports and replaced before the upload; upload errors, pool budget reached |
| `fx.video.playback` | every 2 s: frames shown, dropped (outdated generation) and dropped as too late per second; average and largest distance `clock − ptsUs` of the frame shown and whether the clock is `audio` or `wall` |
| `fx.audio.mixer` | chosen output device and format, changes of rate (streams built anew), sources that cannot be decoded, fallback to the wall clock with the reason |
| `fx.color` | OCIO version, loaded config, number of color spaces and displays |
| `fx.export` | export device, compiled OCIO shader; at debug level per frame the times for recording/upload, GPU and readback |
| `fx.export.dialog` | fallback from the OCIO shader to LUTs or to the CPU with the reason; at the end the number of GPU and CPU frames and the color path |

As `YosuVFX.exe` is a GUI application, the output is best redirected into a file:

```powershell
$env:QT_FORCE_STDERR_LOGGING = "1"
.\build-qt\YosuVFX.exe 2> fx-log.txt
```

Logging can be switched off with `QT_LOGGING_RULES="fx.*=false"`.

What it should say with smooth 24p playback:
- `fx.video.viewer` shows the discrete GPU and no `VULKAN VIEWER FALLBACK`.
- `fx.audio.mixer` shows the output device and no `Falling back to the wall clock`.
- `fx.video.playback` shows about 24 frames per second, about 0 dropped, `lag vs audio clock` and a distance of at most one frame plus decode time.

### Known limits and next steps

- The GUI thread moves the stream window of the mixer along. If it hangs for longer than about 3 s, clips that begin anew in this time stay silent; running clips and the clock are not affected.
- Seeks in MKV files hit to ±1 ms, not to the sample (the time stamps of the container do not resolve samples).
- The waveform peaks have a resolution of 256 samples (5.3 ms). Zoomed in further `AudioDetailCache` reads the visible places again with one peak per 8 samples. The peak cache lies only in RAM; a cache on the drive (same key of path, size and time of change) is not built yet.
- Measuring the latency anew when the device changes has been tested with a simulated change on real hardware (sink opened anew, clock monotonic, second measurement). No real Bluetooth device was available. If a device does not follow the default output, the mixer does not notice the change.
- The mixer does not resample itself; the `AudioSourceReader` of every stream (swresample) delivers at the rate of the mixer. If the output device changes the rate, the mixer builds the streams anew at the new rate at the same position.
- **Frame blending** exists in the export; during playback the viewer shows the first of the two source frames. Optical flow exists only as a node, not for the speed in the Inspector.
- **Audio keys** follow ripple and insert, but not the moving, slip or slide of single clips: they belong to the track.
- Sources with a variable frame rate are treated as constant with their mean rate (`avg_frame_rate`).
- The log2 shaper of the working space stage covers 2⁻¹² to 2¹⁰; negative values (outside the gamut) are held at 2⁻¹² in the **viewer LUT**. The CPU paths and the export (OCIO shader) compute them unchanged. The viewer could use the same OCIO shader as the export; for that the fragment shader would have to be compiled at run time and built anew with every change of color.
- **Video partner in the viewer:** during playback the partner picture of a transition can lag one frame behind (it is updated as soon as it is there); the export always mixes exactly.
- **Fades:** a fade runs to black or as a transition to the track below; there is no free color (except Dip to White).
- **Composition clips:** an open background at a text node goes on showing the clip below.
- **Text:** a very sharp inner angle (W, k) loses at most single pixels in large type, because a letter has 48 texels per em. There are no colored emoji and no switches for ligatures. Effect entries (among them Glow, Merge and the masks) get into the node graph only on the Effects page.
- **Clips below the clip:** beside the topmost clip the viewer keeps at most 16 videos open at once (media nodes and lower tracks together). If there are more, the lowest layers are missing; the export does not have this limit. Without Vulkan the viewer shows neither clip effects nor transform, crop and blend mode.
- **Pixel aspect ratio:** rotations, round masks and blurs in the node graph compute in the grid of the file, so with anamorphic clips in squeezed pixels; *Timeline resolution* computes in square ones. Media nodes in the graph do not heed the pixel aspect ratio of their file. A wrong or missing entry in the file cannot be replaced by hand.
- **Retime:** the sound keeps its speed. Frames between arise by holding or mixing, not by motion estimation.
- **A click fixes the target of the edit.** The clicked clip stays the target of Color and Effects even if the playhead runs on, until "Top clip at playhead" is chosen or the clip is deleted.
- **Node graph, glow, merge, masks, auto-snap:** all limits in detail under [Limits of glow, merge, masks and auto-snap](effects.md#limits-of-glow-merge-masks-keying-and-auto-snap). In short: only sources from the same clip, the Bézier mask has no keys (roto has), only static masks are kept across frames.
- **Effects only for video clips.** Audio clips have no effects. If no video clip lies at the playhead and none is pinned, the panels are empty and changes are refused.
- **The timeline follows page by page.** If the playhead reaches the right edge, the view jumps one page on (no soft scrolling). Whoever scrolls during playback is brought back at the next change of page. At the end of the timeline playback stops and jumps to the start; there is no loop.
- **Cuts announced at very short notice:** if the playhead jumps to only a few pictures before a cut in 8K, the cut waits for its decoder (measured about 0.3 s).
- **Viewer frame from the time stamp:** the timeline frame of a decoded frame is computed from its pts and the clip at the playhead. Frames without pts use the playhead. With two clips of the same source in direct succession a late frame of the previous clip can be clamped into the new clip.
- **Cost of large effects:** without a fixed limit the computing time grows with the number of passes; very long stacks slow playback down instead of being cut off. Tiles keep the memory within bounds. The stride blur is an approximation (prefilter + spaced taps), no exact convolution; GPU and CPU reference compute the same approximation.
- **Fixed Rec.709 luma weights** for saturation, black and white and sharpening. In wide working spaces (ACEScg) that is an approximation.
- **The intermediate format of the effects in the viewer** is RGBA16F (with a 32-bit timeline RGBA32F). Many passes in a row can round minimally in 16F; the export always computes in RGBA32F.
- **Effects in the viewer need Vulkan.** Without Vulkan stills and CPU fallback frames compute only the timeline stack as a CPU reference (`EffectChain::applyReference`), correctly but slowly. This emergency path does not show clip effects and transitions; the export computes them without Vulkan too (CPU reference of the composition).
- **3D:** FBX only with ufbx; details under [3D path, limits and next steps](3d.md#limits-and-next-steps).
- **Color page:** the LUT export leaves out windows. In the viewer the baked working space LUT cannot hold negative values; the export computes them exactly. Stages can be put in parallel, but not wired freely.
- **Scopes:** a still from a pure CPU picture knows only the scale of the output. Stills hold only for the session.
- **Subtitles:** one track, one style. CEA-608 and CEA-708 are read, not written; 708 without colors and positions, only service 1. MXF carries subtitles only burned in or as a file beside it.
- **Effects/Color page without a timeline:** on these pages the timeline is hidden; you navigate through transport, shortcuts and the Edit or Audio page. The Audio page shows the timeline (audio tracks only), because the same widget is moved over; it cannot stand on two pages at once.
- **Theme:** the stylesheet holds for the whole application. Platform dialogs (open file, choose color) use the native style depending on the system.
- **Audio mixer:** gain, pan (constant power, center = unity), mute, solo and master. There are no group buses or plugins; sends go to the LFE and into the room. Keyframes exist for the position of surround tracks, fader and LFE send, not for the pan of stereo tracks. The bars show peak values (the master after the limiter, before the monitor volume), the numbers beside them loudness and true peak. Without a limiter values above 0 dB are limited only at the output.
- **Offscreen UI tests:** the panels are checked offscreen in `timeline_widget_tests` (objects, behavior), the layout in `ui_layout_integrity_tests`; the look can be saved as PNG with `FX_UI_GRAB=<path>`. There are no pixel comparisons of the interface.
- Integer output formats (ProRes, DNxHR, FFV1, H.264) limit values above 1 at the last quantization. Only the EXR sequence keeps values beyond that.
- **Direct handover to the encoder** exists only with NVENC. AMF and Quick Sync get the pictures through host memory; a direct way could not be tested here and is therefore not built.
- **Linux:** the scratch file uses `O_DIRECT` on two I/O threads there instead of io_uring. This part is written but has not been compiled or tested on any Linux system.
- H.264 is fixed to High Profile 8 bit 4:2:0 on purpose, every player plays that. For 10 bit there are HEVC and AV1. HEVC needs a hardware encoder (NVENC, AMF, Quick Sync; Media Foundation 8 bit only), because without GPL there is no software encoder. AV1 runs in software if need be (SVT-AV1), but much more slowly then.
- Which H.264/HEVC/AV1 encoders are available depends on GPU and driver. Tested are NVENC (RTX 5080, all three), AMF (Radeon iGPU, HEVC; it does not offer AV1), OpenH264 and SVT-AV1; Quick Sync is untested for want of an Intel GPU.
- **Hardware decoding** goes through the host-visible pool, not directly from GPU to GPU: the surface of the decoder is transferred once. An import of the CUDA or D3D11 surface into Vulkan would save this step.
- The zero-copy memory is host-visible, the GPU reads it over PCIe. At 4K that is about 33 MB per frame. A transfer into device-local memory on the upload queue would be the next step if PCIe becomes the bottleneck.
- Above 4× the shuttle is silent, and with long GOPs it then shows only keyframes.
