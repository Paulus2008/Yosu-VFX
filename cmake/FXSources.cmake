# Source lists of YosuVFXCore, one variable per module and task.
#
# The library, the application and every test target take their sources from
# these groups, so a new or moved file is listed exactly once (here). The
# groups follow src/backend/<Module>/<Task>/ (see docs/ARCHITECTURE.md).

set(_fx_backend "${CMAKE_CURRENT_LIST_DIR}/../src/backend")
set(_fx_frontend "${CMAKE_CURRENT_LIST_DIR}/../src/frontend")
cmake_path(NORMAL_PATH _fx_backend)
cmake_path(NORMAL_PATH _fx_frontend)

# --- backend/Time: exact rational time, frame mapping, timecode text --------
set(FX_TIME_SOURCES
        ${_fx_backend}/Time/ClipRetime.h
        ${_fx_backend}/Time/RationalTime.cpp
        ${_fx_backend}/Time/RationalTime.h
        ${_fx_backend}/Time/TimeText.cpp
        ${_fx_backend}/Time/TimeText.h)

# --- backend/Concurrency: hand-over between threads without locks -----------
set(FX_CONCURRENCY_SOURCES
        ${_fx_backend}/Concurrency/FramePacer.cpp
        ${_fx_backend}/Concurrency/FramePacer.h
        ${_fx_backend}/Concurrency/WakeSignal.cpp
        ${_fx_backend}/Concurrency/WakeSignal.h
        ${_fx_backend}/Concurrency/SpscRing.h
        ${_fx_backend}/Concurrency/StageQueue.h
        ${_fx_backend}/Concurrency/IndexPool.h
        ${_fx_backend}/Concurrency/Parallel.cpp
        ${_fx_backend}/Concurrency/Parallel.h)

# --- backend/Memory: one budget for the RAM of the caches, NVMe below it ----
# Needs zstd (FX_MEMORY_LIBRARIES).
set(FX_MEMORY_SOURCES
        ${FX_CONCURRENCY_SOURCES}
        ${_fx_backend}/Memory/MemoryTierManager.cpp
        ${_fx_backend}/Memory/MemoryTierManager.h
        ${_fx_backend}/Memory/ScratchFile.h
        ${_fx_backend}/Memory/ScratchSpace.h
        ${_fx_backend}/Memory/ScratchTransfer.h)
if(WIN32)
    list(APPEND FX_MEMORY_SOURCES ${_fx_backend}/Memory/ScratchFileWindows.cpp)
else()
    list(APPEND FX_MEMORY_SOURCES ${_fx_backend}/Memory/ScratchFilePosix.cpp)
endif()
set(FX_MEMORY_LIBRARIES zstd::libzstd)

# --- backend/Profiling: fixed CPU / GPU measuring points (header only) -------
set(FX_PROFILING_SOURCES
        ${_fx_backend}/Profiling/PerfProbe.h)

# --- backend/Diagnostics: reports of crashes (FX_DIAGNOSTICS_LIBRARIES) ------
set(FX_DIAGNOSTICS_SOURCES
        ${_fx_backend}/Diagnostics/CrashInternals.h
        ${_fx_backend}/Diagnostics/CrashReporter.cpp
        ${_fx_backend}/Diagnostics/CrashReporter.h
        ${_fx_backend}/Diagnostics/CrashSymbols.cpp
        ${_fx_backend}/Diagnostics/CrashSymbols.h)
if(WIN32)
    list(APPEND FX_DIAGNOSTICS_SOURCES ${_fx_backend}/Diagnostics/CrashHandlersWindows.cpp)
    set(FX_DIAGNOSTICS_LIBRARIES dbghelp)
else()
    list(APPEND FX_DIAGNOSTICS_SOURCES ${_fx_backend}/Diagnostics/CrashHandlersPosix.cpp)
    set(FX_DIAGNOSTICS_LIBRARIES "")
endif()

# --- backend/Conform: cuts to and from other programs, their originals -------
# Needs resources/conform.qrc (AAF), the decoders and FX_TIME_SOURCES.
set(FX_CONTROL_SURFACE_SOURCES
        ${_fx_backend}/ControlSurface/MackieProtocol.cpp
        ${_fx_backend}/ControlSurface/MackieProtocol.h
        ${_fx_backend}/ControlSurface/MackieSurface.cpp
        ${_fx_backend}/ControlSurface/MackieSurface.h
        ${_fx_backend}/ControlSurface/MidiPort.cpp
        ${_fx_backend}/ControlSurface/MidiPort.h
        ${_fx_backend}/ControlSurface/SurfaceControls.cpp
        ${_fx_backend}/ControlSurface/SurfaceControls.h
        ${_fx_backend}/ControlSurface/SurfaceDevice.h
        ${_fx_backend}/ControlSurface/SurfaceInbox.cpp
        ${_fx_backend}/ControlSurface/SurfaceInbox.h
        ${_fx_backend}/ControlSurface/TangentHub.cpp
        ${_fx_backend}/ControlSurface/TangentHub.h
        ${_fx_backend}/ControlSurface/TangentProtocol.cpp
        ${_fx_backend}/ControlSurface/TangentProtocol.h)
set(FX_VIDEO_OUTPUT_SOURCES
        ${_fx_backend}/VideoOutput/OutputFormat.cpp
        ${_fx_backend}/VideoOutput/OutputFormat.h
        ${_fx_backend}/VideoOutput/VideoOutput.cpp
        ${_fx_backend}/VideoOutput/VideoOutput.h
        ${_fx_backend}/VideoOutput/VideoOutputDevice.cpp
        ${_fx_backend}/VideoOutput/VideoOutputDevice.h
        ${_fx_backend}/VideoOutput/VulkanOutputPacker.cpp
        ${_fx_backend}/VideoOutput/VulkanOutputPacker.h
        ${_fx_backend}/VideoOutput/Devices/LoopbackDevice.cpp
        ${_fx_backend}/VideoOutput/Devices/LoopbackDevice.h
        ${_fx_backend}/VideoOutput/Devices/NdiDevice.cpp
        ${_fx_backend}/VideoOutput/Devices/NdiDevice.h
        ${_fx_backend}/VideoOutput/Devices/PacedDevice.cpp
        ${_fx_backend}/VideoOutput/Devices/PacedDevice.h)
set(FX_CONFORM_SOURCES
        ${_fx_backend}/Conform/AafFormat.cpp
        ${_fx_backend}/Conform/CompoundFile.cpp
        ${_fx_backend}/Conform/CompoundFile.h
        ${_fx_backend}/Conform/EdlFormat.cpp
        ${_fx_backend}/Conform/ExchangeFormat.cpp
        ${_fx_backend}/Conform/ExchangeFormat.h
        ${_fx_backend}/Conform/ExchangeTimeline.cpp
        ${_fx_backend}/Conform/ExchangeTimeline.h
        ${_fx_backend}/Conform/FcpXmlFormat.cpp
        ${_fx_backend}/Conform/MediaMatcher.cpp
        ${_fx_backend}/Conform/MediaMatcher.h
        ${_fx_backend}/Conform/OriginalProbe.cpp
        ${_fx_backend}/Conform/OriginalProbe.h
        ${_fx_backend}/Conform/OtioFormat.cpp)

# --- backend/Animation: keyframes of one value (effects, audio positions) ----
# Part of the groups of its users (FX_EFFECTS_SOURCES, FX_AUDIO_MIX_SOURCES).
set(FX_ANIMATION_SOURCES
        ${_fx_backend}/Animation/KeyframeTrack.cpp
        ${_fx_backend}/Animation/KeyframeTrack.h
        ${_fx_backend}/Animation/LevelAutomation.cpp
        ${_fx_backend}/Animation/LevelAutomation.h)

# --- backend/Audio ----------------------------------------------------------
# Decode: media file -> interleaved float, stereo or all channels (FFmpeg).
set(FX_AUDIO_DECODE_SOURCES
        ${_fx_backend}/Audio/Decode/AudioFileDecoder.cpp
        ${_fx_backend}/Audio/Decode/AudioFileDecoder.h
        ${_fx_backend}/Audio/Decode/AudioSourceReader.cpp
        ${_fx_backend}/Audio/Decode/AudioSourceReader.h
        ${_fx_backend}/Audio/Decode/FFmpegAudioMedia.cpp
        ${_fx_backend}/Audio/Decode/FFmpegAudioMedia.h
        ${_fx_backend}/Audio/Decode/WaveSpeakers.cpp
        ${_fx_backend}/Audio/Decode/WaveSpeakers.h)
# Spatial: channel layouts and their names in ADM, positions with keys, panner, beds, headphones.
set(FX_AUDIO_SPATIAL_SOURCES
        ${FX_ANIMATION_SOURCES}
        ${_fx_backend}/Audio/Spatial/AdmSpeakers.cpp
        ${_fx_backend}/Audio/Spatial/AdmSpeakers.h
        ${_fx_backend}/Audio/Spatial/AmbisonicDecoder.cpp
        ${_fx_backend}/Audio/Spatial/AmbisonicDecoder.h
        ${_fx_backend}/Audio/Spatial/BedRouter.cpp
        ${_fx_backend}/Audio/Spatial/BedRouter.h
        ${_fx_backend}/Audio/Spatial/BinauralRenderer.cpp
        ${_fx_backend}/Audio/Spatial/BinauralRenderer.h
        ${_fx_backend}/Audio/Spatial/KeyedValues.h
        ${_fx_backend}/Audio/Spatial/SoundfieldRotation.h
        ${_fx_backend}/Audio/Spatial/SpatialPanner.cpp
        ${_fx_backend}/Audio/Spatial/SpatialPanner.h
        ${_fx_backend}/Audio/Spatial/SpatialTrack.cpp
        ${_fx_backend}/Audio/Spatial/SpatialTrack.h
        ${_fx_backend}/Audio/Spatial/ChannelLayoutDescriptor.cpp
        ${_fx_backend}/Audio/Spatial/ChannelLayoutDescriptor.h
        ${_fx_backend}/Audio/Spatial/SpeakerLayout.cpp
        ${_fx_backend}/Audio/Spatial/SpeakerLayout.h)
# Dsp: processing on the audio thread without allocation: transform, filters,
# dynamics, sub-harmonics, the strip of a track, convolution reverb.
set(FX_AUDIO_DSP_SOURCES
        ${_fx_backend}/Audio/Dsp/Biquad.cpp
        ${_fx_backend}/Audio/Dsp/Biquad.h
        ${_fx_backend}/Audio/Dsp/ChannelStrip.cpp
        ${_fx_backend}/Audio/Dsp/ChannelStrip.h
        ${_fx_backend}/Audio/Dsp/ConvolutionReverb.cpp
        ${_fx_backend}/Audio/Dsp/ConvolutionReverb.h
        ${_fx_backend}/Audio/Dsp/Dynamics.cpp
        ${_fx_backend}/Audio/Dsp/Dynamics.h
        ${_fx_backend}/Audio/Dsp/Fft.h
        ${_fx_backend}/Audio/Dsp/ParametricEq.cpp
        ${_fx_backend}/Audio/Dsp/ParametricEq.h
        ${_fx_backend}/Audio/Dsp/RoomResponse.cpp
        ${_fx_backend}/Audio/Dsp/RoomResponse.h
        ${_fx_backend}/Audio/Dsp/SubHarmonics.cpp
        ${_fx_backend}/Audio/Dsp/SubHarmonics.h)
# Mix: channel strips (AudioMix) and the sample-accurate mix (AudioMixPlan).
set(FX_AUDIO_MIX_SOURCES
        ${FX_AUDIO_SPATIAL_SOURCES}
        ${FX_AUDIO_DSP_SOURCES}
        ${_fx_backend}/Audio/Mix/AudioMix.cpp
        ${_fx_backend}/Audio/Mix/AudioMix.h
        ${_fx_backend}/Audio/Mix/AudioMixdown.cpp
        ${_fx_backend}/Audio/Mix/AudioMixdown.h
        ${_fx_backend}/Audio/Mix/MixSettingsJson.cpp
        ${_fx_backend}/Audio/Mix/MixSettingsJson.h
        ${_fx_backend}/Audio/Mix/SpeakerSends.h)
# Head-related responses from SOFA files (FX_SOFA_LIBRARIES: libmysofa).
set(FX_AUDIO_HRTF_SOURCES
        ${_fx_backend}/Audio/Spatial/HeadModel.cpp
        ${_fx_backend}/Audio/Spatial/HeadModel.h
        ${_fx_backend}/Audio/Spatial/SofaFile.cpp
        ${_fx_backend}/Audio/Spatial/SofaFile.h)
# Master: LFE filter, true-peak limiter and loudness meter of the bus, the
# same for playback and export.
set(FX_AUDIO_MASTER_SOURCES
        ${_fx_backend}/Audio/Master/BandLimiter.cpp
        ${_fx_backend}/Audio/Master/BandLimiter.h
        ${_fx_backend}/Audio/Master/BusDelay.h
        ${_fx_backend}/Audio/Master/GainEnvelope.cpp
        ${_fx_backend}/Audio/Master/GainEnvelope.h
        ${_fx_backend}/Audio/Master/Kaiser.h
        ${_fx_backend}/Audio/Master/LfeCrossover.cpp
        ${_fx_backend}/Audio/Master/LfeCrossover.h
        ${_fx_backend}/Audio/Master/LoudnessMeter.cpp
        ${_fx_backend}/Audio/Master/LoudnessMeter.h
        ${_fx_backend}/Audio/Master/MasterLimiter.cpp
        ${_fx_backend}/Audio/Master/MasterLimiter.h
        ${_fx_backend}/Audio/Master/TruePeak.cpp
        ${_fx_backend}/Audio/Master/TruePeak.h)
# Playback: timeline mixer on the audio device, master clock, latency, direct
# output to one device (Windows: WASAPI and ASIO; macOS: Core Audio, FX_AUDIO_PLAYBACK_LIBRARIES).
set(FX_AUDIO_PLAYBACK_SOURCES
        ${_fx_backend}/Audio/Playback/AudioMixer.cpp
        ${_fx_backend}/Audio/Playback/AudioTap.cpp
        ${_fx_backend}/Audio/Playback/AudioTap.h
        ${_fx_backend}/Audio/Playback/AudioMixer.h
        ${_fx_backend}/Audio/Meter/LaneEnvelopes.cpp
        ${_fx_backend}/Audio/Meter/LaneEnvelopes.h
        ${_fx_backend}/Audio/Meter/SpectrumAnalyzer.cpp
        ${_fx_backend}/Audio/Meter/SpectrumAnalyzer.h
        ${_fx_backend}/Audio/Playback/DeviceLatencyEstimator.h
        ${_fx_backend}/Audio/Playback/DirectBackends.h
        ${_fx_backend}/Audio/Playback/DirectOutput.cpp
        ${_fx_backend}/Audio/Playback/DirectOutput.h
        # Recording: system inputs and ASIO -> ring -> WAV
        ${_fx_backend}/Audio/Record/AudioInput.cpp
        ${_fx_backend}/Audio/Record/AudioInput.h
        ${_fx_backend}/Audio/Record/AudioRecorder.cpp
        ${_fx_backend}/Audio/Record/AudioRecorder.h
        ${_fx_backend}/Audio/Record/WaveFileWriter.cpp
        ${_fx_backend}/Audio/Record/WaveFileWriter.h
        # Any speed but 1: J-K-L shuttle and scrubbing
        ${_fx_backend}/Audio/Playback/GrainStretcher.cpp
        ${_fx_backend}/Audio/Playback/GrainStretcher.h
        ${_fx_backend}/Audio/Playback/ShuttleAudio.cpp
        ${_fx_backend}/Audio/Playback/ShuttleAudio.h)
set(FX_AUDIO_PLAYBACK_LIBRARIES "")
if(WIN32)
    list(APPEND FX_AUDIO_PLAYBACK_SOURCES
        ${_fx_backend}/Audio/Playback/AsioDriver.h
        ${_fx_backend}/Audio/Playback/AsioHost.cpp
        ${_fx_backend}/Audio/Playback/WasapiOutput.cpp)
    set(FX_AUDIO_PLAYBACK_LIBRARIES avrt ole32)
elseif(APPLE)
    list(APPEND FX_AUDIO_PLAYBACK_SOURCES ${_fx_backend}/Audio/Playback/CoreAudioOutput.cpp)
    set(FX_AUDIO_PLAYBACK_LIBRARIES "-framework CoreAudio" "-framework CoreFoundation")
endif()
# Stream: bounded ring per clip, filled by a decode worker, read lock-free;
# the offline mix of the exports and the waveform peak cache.
set(FX_AUDIO_STREAM_SOURCES
        ${FX_AUDIO_MASTER_SOURCES}
        ${_fx_backend}/Audio/Stream/AudioStream.cpp
        ${_fx_backend}/Audio/Stream/AudioStream.h
        ${_fx_backend}/Audio/Stream/AudioStreamWorker.cpp
        ${_fx_backend}/Audio/Stream/AudioStreamWorker.h
        ${FX_CONCURRENCY_SOURCES}
        ${_fx_backend}/Audio/Decode/AudioSourceRef.h
        ${_fx_backend}/Audio/Stream/AudioPeakCache.cpp
        ${_fx_backend}/Audio/Stream/AudioPeakCache.h
        ${_fx_backend}/Audio/Stream/AudioPeaks.cpp
        ${_fx_backend}/Audio/Stream/AudioPeaks.h
        ${_fx_backend}/Audio/Stream/AudioDetailCache.cpp
        ${_fx_backend}/Audio/Stream/AudioDetailCache.h
        ${_fx_backend}/Audio/Stream/OfflineMix.cpp
        ${_fx_backend}/Audio/Stream/OfflineMix.h
        ${_fx_backend}/Audio/Stream/SequentialClipReader.cpp
        ${_fx_backend}/Audio/Stream/SequentialClipReader.h)
# How the bundled sounds and music were made: for tools/sound_library and the tests only.
set(FX_AUDIO_SYNTHESIS_SOURCES
        ${_fx_backend}/Audio/Library/Music/Instruments.cpp
        ${_fx_backend}/Audio/Library/Music/Instruments.h
        ${_fx_backend}/Audio/Library/Music/LoopScores.cpp
        ${_fx_backend}/Audio/Library/Music/SceneScores.cpp
        ${_fx_backend}/Audio/Library/Music/Track.h
        ${_fx_backend}/Audio/Library/MusicSynthesis.cpp
        ${_fx_backend}/Audio/Library/MusicSynthesis.h
        ${_fx_backend}/Audio/Library/Recipes/DestructionRecipes.cpp
        ${_fx_backend}/Audio/Library/Recipes/DocumentaryRecipes.cpp
        ${_fx_backend}/Audio/Library/Recipes/NatureRecipes.cpp
        ${_fx_backend}/Audio/Library/Recipes/SciFiRecipes.cpp
        ${_fx_backend}/Audio/Library/Recipes/ThrillerRecipes.cpp
        ${_fx_backend}/Audio/Library/Recipes/TransitionRecipes.cpp
        ${_fx_backend}/Audio/Library/SoundStage.cpp
        ${_fx_backend}/Audio/Library/SoundStage.h
        ${_fx_backend}/Audio/Library/SoundSynthesis.cpp
        ${_fx_backend}/Audio/Library/SoundSynthesis.h
        ${_fx_backend}/Audio/Library/SynthesisParts.h)
# Sync: how recordings of one event lie to each other in time.
set(FX_AUDIO_SOURCES
        ${_fx_backend}/Audio/Sync/SoundSync.cpp
        ${_fx_backend}/Audio/Sync/SoundSync.h
        ${_fx_backend}/Audio/Library/SoundCatalog.cpp
        ${_fx_backend}/Audio/Library/SoundCatalog.h
        ${_fx_backend}/Audio/Library/SoundSearch.cpp
        ${_fx_backend}/Audio/Library/SoundSearch.h
        ${_fx_backend}/Search/WordMatch.cpp
        ${_fx_backend}/Search/WordMatch.h
        ${FX_AUDIO_DECODE_SOURCES}
        ${FX_AUDIO_STREAM_SOURCES}
        ${FX_AUDIO_MIX_SOURCES}
        ${FX_AUDIO_HRTF_SOURCES}
        ${FX_AUDIO_PLAYBACK_SOURCES})

# --- backend/Color: OpenColorIO (the only module that uses it) -------------
set(FX_COLOR_SOURCES
        ${_fx_backend}/Color/ColorManagement.cpp
        ${_fx_backend}/Color/ColorManagement.h
        ${_fx_backend}/Color/ColorLut3D.h
        ${_fx_backend}/Color/ColorGpuShader.h
        ${_fx_backend}/Color/Signal/SignalLimit.cpp
        ${_fx_backend}/Color/Signal/SignalLimit.h
        ${_fx_backend}/Color/Signal/SignalMapping.cpp
        ${_fx_backend}/Color/Signal/SignalMapping.h
        ${_fx_backend}/Color/Signal/VideoScopes.cpp
        ${_fx_backend}/Color/Signal/VideoScopes.h
        ${_fx_backend}/Color/Signal/VideoSignal.cpp
        ${_fx_backend}/Color/Signal/VideoSignal.h)

# --- backend/Footage: decoded frames of a file for background analyses -------
set(FX_FOOTAGE_SOURCES
        ${_fx_backend}/Footage/FootageReader.cpp
        ${_fx_backend}/Footage/FootageReader.h
        # Frame description shared with the viewer decoder.
        ${_fx_backend}/Viewer/Decode/DecodedPicture.cpp
        ${_fx_backend}/Viewer/Decode/DecodedPicture.h)

# --- backend/Tracking: global motion tracker ---------------------------------
# Model: motion matrices and parameters, the measured track (the analysis
# cache of a tracker node), the value layout of the tracking nodes. Pure data;
# the effect graph uses it, so it is part of FX_EFFECTS_SOURCES.
set(FX_TRACKING_MODEL_SOURCES
        ${_fx_backend}/Geometry/PictureWindow.h
        ${_fx_backend}/Geometry/Transform2D.h
        ${_fx_backend}/Tracking/Model/MotionMatrix.cpp
        ${_fx_backend}/Tracking/Model/MotionMatrix.h
        ${_fx_backend}/Tracking/Model/Corners.cpp
        ${_fx_backend}/Tracking/Model/Corners.h
        ${_fx_backend}/Tracking/Model/PlanarParameters.cpp
        ${_fx_backend}/Tracking/Model/PlanarParameters.h
        ${_fx_backend}/Tracking/Model/MotionTrack.cpp
        ${_fx_backend}/Tracking/Model/MotionTrack.h
        ${_fx_backend}/Tracking/Model/TrackerParameters.cpp
        ${_fx_backend}/Tracking/Model/TrackerParameters.h
        # Camera Tracker (3D): the data package, the node values, the
        # geometry and how a Camera 3D reads a track (used by the graph).
        ${_fx_backend}/Tracking/Camera/CameraTrackData.cpp
        ${_fx_backend}/Tracking/Camera/CameraTrackData.h
        ${_fx_backend}/Tracking/Camera/CameraTrackerParameters.cpp
        ${_fx_backend}/Tracking/Camera/CameraTrackerParameters.h
        ${_fx_backend}/Tracking/Camera/CameraGeometry.cpp
        ${_fx_backend}/Tracking/Camera/CameraGeometry.h
        ${_fx_backend}/Tracking/Camera/CameraTrackBinding.cpp
        ${_fx_backend}/Tracking/Camera/CameraTrackBinding.h)
# Estimate: pyramid, dense grid flow, robust model fit, frame quality, planes.
# Analysis: the analysis loop with its per-frame cache keys, the FFmpeg luma
# reader and the background worker (header only, all trackers). Keys: smoothing, keyframe reduction,
# markers. Needs FFmpeg and the effects.
set(FX_TRACKING_SOURCES
        ${FX_CONCURRENCY_SOURCES}
        ${_fx_backend}/Tracking/Estimate/LumaImage.h
        ${_fx_backend}/Tracking/Estimate/ImagePyramid.cpp
        ${_fx_backend}/Tracking/Estimate/ImagePyramid.h
        ${_fx_backend}/Tracking/Estimate/PyramidalFlow.cpp
        ${_fx_backend}/Tracking/Estimate/PyramidalFlow.h
        ${_fx_backend}/Tracking/Estimate/RobustMotionFit.cpp
        ${_fx_backend}/Tracking/Estimate/RobustMotionFit.h
        ${_fx_backend}/Tracking/Estimate/FrameQuality.cpp
        ${_fx_backend}/Tracking/Estimate/FrameQuality.h
        ${_fx_backend}/Tracking/Estimate/LumaFilter.cpp
        ${_fx_backend}/Tracking/Estimate/LumaFilter.h
        ${_fx_backend}/Tracking/Estimate/PlanarEstimator.cpp
        ${_fx_backend}/Tracking/Estimate/PlanarEstimator.h
        ${_fx_backend}/Tracking/Estimate/GlobalMotionEstimator.cpp
        ${_fx_backend}/Tracking/Estimate/GlobalMotionEstimator.h
        ${_fx_backend}/Tracking/Analysis/TrackAnalyzer.cpp
        ${_fx_backend}/Tracking/Analysis/TrackAnalyzer.h
        ${FX_FOOTAGE_SOURCES}
        ${_fx_backend}/Tracking/Analysis/LumaFrameReader.cpp
        ${_fx_backend}/Tracking/Analysis/PrefetchFrameSource.cpp
        ${_fx_backend}/Tracking/Analysis/LumaFrameReader.h
        ${_fx_backend}/Tracking/Analysis/AnalysisWorker.h
        ${_fx_backend}/Tracking/Analysis/PlanarAnalyzer.cpp
        ${_fx_backend}/Tracking/Analysis/PlanarAnalyzer.h
        ${_fx_backend}/Tracking/Keys/PlanarKeyWriter.cpp
        ${_fx_backend}/Tracking/Keys/PlanarKeyWriter.h
        ${_fx_backend}/Tracking/Keys/TrackKeyWriter.cpp
        ${_fx_backend}/Tracking/Keys/TrackKeyWriter.h
        # Camera Tracker (3D): features, two-view geometry, solver with
        # bundle adjustment, world alignment, the run and its worker.
        ${_fx_backend}/Tracking/Camera/FeatureTracker.cpp
        ${_fx_backend}/Tracking/Camera/FeatureTracker.h
        ${_fx_backend}/Tracking/Camera/EpipolarGeometry.cpp
        ${_fx_backend}/Tracking/Camera/EpipolarGeometry.h
        ${_fx_backend}/Tracking/Camera/CameraSolver.cpp
        ${_fx_backend}/Tracking/Camera/CameraSolver.h
        ${_fx_backend}/Tracking/Camera/CameraAlignment.cpp
        ${_fx_backend}/Tracking/Camera/CameraAlignment.h
        ${_fx_backend}/Tracking/Camera/CameraTrackAnalyzer.cpp
        ${_fx_backend}/Tracking/Camera/CameraTrackAnalyzer.h)

# --- backend/Scene3D: the 3D path (scene data, import, render data) ---------
# Model: math, the SoA scene tables, meshes, cameras, Merge3D and the graph
# layout of the 3D nodes (parameters, recipe, the host hook), the GPU blocks.
# Pure data, no Qt widgets, no Vulkan; the effect graph compiles 3D nodes into a recipe, so it is part of
# FX_EFFECTS_SOURCES.
set(FX_SCENE3D_MODEL_SOURCES
        ${_fx_backend}/Scene3D/Math/Matrix4.cpp
        ${_fx_backend}/Scene3D/Math/Inertia.h
        ${_fx_backend}/Scene3D/Math/Matrix4.h
        ${_fx_backend}/Scene3D/Model/Hash64.h
        ${_fx_backend}/Scene3D/Model/Camera3D.cpp
        ${_fx_backend}/Scene3D/Model/Camera3D.h
        ${_fx_backend}/Scene3D/Model/MeshData.cpp
        ${_fx_backend}/Scene3D/Model/MeshData.h
        ${_fx_backend}/Scene3D/Model/SceneSurface.h
        ${_fx_backend}/Scene3D/Model/Scene3D.cpp
        ${_fx_backend}/Scene3D/Model/Scene3D.h
        ${_fx_backend}/Scene3D/Model/Merge3D.cpp
        ${_fx_backend}/Scene3D/Model/Merge3D.h
        ${_fx_backend}/Scene3D/Model/TextShape.h
        ${_fx_backend}/Scene3D/Graph/SceneParameters.cpp
        ${_fx_backend}/Scene3D/Graph/SceneParameters.h
        ${_fx_backend}/Scene3D/Graph/SceneManagers.cpp
        ${_fx_backend}/Scene3D/Graph/SceneManagers.h
        ${_fx_backend}/Scene3D/Graph/SceneRecipe.cpp
        ${_fx_backend}/Scene3D/Graph/SceneRecipe.h
        ${_fx_backend}/Scene3D/Graph/SceneLayers.h
        ${_fx_backend}/Simulation/LifeCurves.cpp
        ${_fx_backend}/Simulation/LifeCurves.h
        ${_fx_backend}/Simulation/SimulationParameters.h
        ${_fx_backend}/Simulation/Rigid/RigidFrame.cpp
        ${_fx_backend}/Simulation/Rigid/RigidFrame.h
        ${_fx_backend}/Simulation/SimulationRecipe.cpp
        ${_fx_backend}/Simulation/SimulationRecipe.h
        ${_fx_backend}/Scene3D/Graph/SceneHost.cpp
        ${_fx_backend}/Scene3D/Graph/SceneHost.h
        ${_fx_backend}/Scene3D/Render/SceneClusters.cpp
        ${_fx_backend}/Scene3D/Render/SceneClusters.h
        ${_fx_backend}/Scene3D/Render/SceneFrameData.cpp
        ${_fx_backend}/Scene3D/Render/SceneMotion.cpp
        ${_fx_backend}/Scene3D/Render/SceneMotion.h
        ${_fx_backend}/Scene3D/Render/SceneFrameData.h
        ${_fx_backend}/Scene3D/Render/OrbitCamera.cpp
        ${_fx_backend}/Scene3D/Render/OrbitCamera.h
        ${_fx_backend}/Scene3D/Render/Gizmo.cpp
        ${_fx_backend}/Scene3D/Render/Gizmo.h)
# Import (OBJ always; USD from its add-on; FBX with FX_WITH_UFBX), the
# recipe evaluator and the CPU side of rendering (GPU blocks, cache key,
# overlay geometry). No Vulkan.
set(FX_SCENE3D_SOURCES
        ${_fx_backend}/Scene3D/Import/CoordinateConvention.cpp
        ${_fx_backend}/Scene3D/Import/CoordinateConvention.h
        ${_fx_backend}/Scene3D/Import/SceneImporter.cpp
        ${_fx_backend}/Scene3D/Import/SceneImporter.h
        ${_fx_backend}/Scene3D/Import/TextNumbers.h
        ${_fx_backend}/Scene3D/Import/ObjImporter.cpp
        ${_fx_backend}/Scene3D/Import/UsdAddon.cpp
        ${_fx_backend}/Scene3D/Import/UsdAddon.h
        ${_fx_backend}/Scene3D/Import/FbxImporter.cpp
        ${_fx_backend}/Scene3D/Import/FileSet.cpp
        ${_fx_backend}/Scene3D/Import/FileSet.h
        ${_fx_backend}/Scene3D/Import/MaterialLibrary.cpp
        ${_fx_backend}/Scene3D/Import/MaterialLibrary.h
        ${_fx_backend}/Scene3D/Import/SceneAssetCache.cpp
        ${_fx_backend}/Scene3D/Import/SceneAssetCache.h
        ${_fx_backend}/Scene3D/Model/ExtrudedText.cpp
        ${_fx_backend}/Scene3D/Model/ExtrudedText.h
        ${_fx_backend}/Scene3D/Graph/SceneEvaluator.cpp
        ${_fx_backend}/Scene3D/Graph/SceneEvaluator.h
        ${_fx_backend}/Scene3D/Render/Render3DCache.h
        ${_fx_backend}/Scene3D/Render/ViewportOverlay.cpp
        ${_fx_backend}/Scene3D/Render/ViewportOverlay.h
        # Simulation: a frame of it as the solvers read it
        ${_fx_backend}/Simulation/SignedDistance.cpp
        ${_fx_backend}/Simulation/SignedDistance.h
        ${_fx_backend}/Simulation/ParticleChunk.h
        ${_fx_backend}/Simulation/SimulationFrame.h
        ${_fx_backend}/Simulation/OceanSpectrum.cpp
        ${_fx_backend}/Simulation/OceanSpectrum.h
        ${_fx_backend}/Simulation/Deformable/DeformableModel.cpp
        ${_fx_backend}/Simulation/Deformable/DeformableModel.h
        ${_fx_backend}/Simulation/SimulationStep.cpp
        ${_fx_backend}/Simulation/SimulationStep.h
        # Fields: expressions and 3D paint that forces, sources and glue read
        ${_fx_backend}/Simulation/Fields/FieldProgram.cpp
        ${_fx_backend}/Simulation/Fields/FieldProgram.h
        ${_fx_backend}/Simulation/Fields/FieldStrokes.cpp
        ${_fx_backend}/Simulation/Fields/FieldStrokes.h
        ${_fx_backend}/Simulation/Fields/FlowNoise.cpp
        ${_fx_backend}/Simulation/Fields/FlowNoise.h
        ${_fx_backend}/Simulation/Fields/SimulationField.cpp
        ${_fx_backend}/Simulation/Fields/SimulationField.h
        # Rigid bodies: cutting, forces, the world (Jolt Physics)
        ${_fx_backend}/Simulation/Rigid/RigidFlow.cpp
        ${_fx_backend}/Simulation/Rigid/RigidFlow.h
        ${_fx_backend}/Simulation/Rigid/RigidForces.cpp
        ${_fx_backend}/Simulation/Rigid/RigidForces.h
        ${_fx_backend}/Simulation/Rigid/RigidScene.cpp
        ${_fx_backend}/Simulation/Rigid/RigidScene.h
        ${_fx_backend}/Simulation/Rigid/RigidSolid.cpp
        ${_fx_backend}/Simulation/Rigid/RigidSolid.h
        ${_fx_backend}/Simulation/Rigid/RigidWorld.cpp
        ${_fx_backend}/Simulation/Rigid/RigidWorld.h)

# Deep samples in memory: files and the GPU side read them.
set(FX_DEEP_SOURCES
        ${_fx_backend}/Deep/DeepImage.cpp
        ${_fx_backend}/Deep/DeepImage.h
        ${_fx_backend}/RenderCore/Scene3D/HalfFloat.cpp
        ${_fx_backend}/RenderCore/Scene3D/HalfFloat.h)

# --- backend/ImageIO: EXR layers (AOVs), picture sequences, stills -------------
set(FX_IMAGE_IO_SOURCES
        ${_fx_backend}/ImageIO/Cryptomatte.cpp
        ${_fx_backend}/ImageIO/Cryptomatte.h
        ${FX_DEEP_SOURCES}
        ${_fx_backend}/ImageIO/ExrFile.cpp
        ${_fx_backend}/ImageIO/ExrFile.h
        ${_fx_backend}/ImageIO/ImageSequence.cpp
        ${_fx_backend}/ImageIO/ImageSequence.h
        ${_fx_backend}/ImageIO/StillImageReader.cpp
        ${_fx_backend}/ImageIO/StillImageReader.h)

# --- backend/Effects: data and CPU reference, no Vulkan, no OCIO ------------
set(FX_EFFECTS_SOURCES
        ${_fx_backend}/Concurrency/Parallel.cpp
        # Names of pictures and of their layers (also of ImageIO and Viewer).
        ${_fx_backend}/ImageIO/MediaAddress.cpp
        ${_fx_backend}/ImageIO/MediaAddress.h
        ${_fx_backend}/ImageIO/MediaKind.h
        ${FX_ANIMATION_SOURCES}
        ${FX_TRACKING_MODEL_SOURCES}
        ${FX_SCENE3D_MODEL_SOURCES}
        # Catalog: definitions, one library module per category
        ${_fx_backend}/Effects/Catalog/ClipLook.cpp
        ${_fx_backend}/Effects/Catalog/ClipLook.h
        ${_fx_backend}/Effects/Catalog/EffectCatalog.cpp
        ${_fx_backend}/Effects/Catalog/EffectCatalog.h
        ${_fx_backend}/Effects/Catalog/MaskValues.h
        ${_fx_backend}/Effects/Catalog/NodeSearch.cpp
        ${_fx_backend}/Effects/Catalog/NodeSearch.h
        ${_fx_backend}/Search/WordMatch.cpp
        ${_fx_backend}/Search/WordMatch.h
        ${_fx_backend}/Effects/Catalog/Library/EffectLibrary.h
        ${_fx_backend}/Effects/Catalog/Library/ColorEffects.cpp
        ${_fx_backend}/Effects/Catalog/Library/BlurSharpenEffects.cpp
        ${_fx_backend}/Effects/Catalog/Library/StylizeEffects.cpp
        ${_fx_backend}/Effects/Catalog/Library/CompositeEffects.cpp
        ${_fx_backend}/Effects/Catalog/Library/TransformEffects.cpp
        ${_fx_backend}/Effects/Catalog/Library/TransformMotion.h
        ${_fx_backend}/Effects/Catalog/Library/ChannelEffects.cpp
        ${_fx_backend}/Effects/Catalog/Library/WarpEffects.cpp
        ${_fx_backend}/Effects/Catalog/Library/PlanarEffects.cpp
        ${_fx_backend}/Effects/Catalog/Library/DefocusEffects.cpp
        ${_fx_backend}/Effects/Catalog/Library/MotionEffects.cpp
        ${_fx_backend}/Effects/Motion/Retime.cpp
        ${_fx_backend}/Effects/Motion/Retime.h
        ${_fx_backend}/Effects/Defocus/DefocusParameters.h
        ${_fx_backend}/Effects/Defocus/DefocusProgram.cpp
        ${_fx_backend}/Effects/Defocus/DefocusProgram.h
        ${_fx_backend}/Effects/Kernels/DefocusKernels.cpp
        ${_fx_backend}/Effects/Kernels/DefocusKernels.h
        ${_fx_backend}/Effects/Catalog/Library/PaintEffects.cpp
        ${_fx_backend}/Effects/Kernels/PaintKernel.cpp
        ${_fx_backend}/Effects/Kernels/PaintKernel.h
        ${_fx_backend}/Effects/Roto/PaintProgram.cpp
        ${_fx_backend}/Effects/Roto/PaintProgram.h
        ${_fx_backend}/Effects/Roto/RotoDocument.cpp
        ${_fx_backend}/Effects/Roto/RotoDocument.h
        ${_fx_backend}/Effects/Roto/RotoMotion.cpp
        ${_fx_backend}/Effects/Roto/RotoMotion.h
        ${_fx_backend}/Effects/Roto/RotoParameters.h
        ${_fx_backend}/Effects/Roto/RotoShape.cpp
        ${_fx_backend}/Effects/Roto/RotoShape.h
        ${_fx_backend}/Effects/Roto/RotoStroke.cpp
        ${_fx_backend}/Effects/Roto/RotoStroke.h
        ${_fx_backend}/Effects/Defocus/FocusProbe.cpp
        ${_fx_backend}/Effects/Defocus/FocusProbe.h
        ${_fx_backend}/Effects/Channels/ChannelRouting.cpp
        ${_fx_backend}/Effects/Channels/ChannelRouting.h
        ${_fx_backend}/Effects/Channels/CryptoOutput.h
        ${_fx_backend}/OpenFx/OfxPlugin.cpp
        ${_fx_backend}/OpenFx/OfxPlugin.h
        ${_fx_backend}/OpenFx/OfxRecipe.cpp
        ${_fx_backend}/OpenFx/OfxRecipe.h
        ${_fx_backend}/Deep/DeepRecipe.cpp
        ${_fx_backend}/Deep/DeepRecipe.h
        ${_fx_backend}/Effects/Catalog/Library/DeepEffects.cpp
        ${_fx_backend}/Effects/Channels/LayerTap.cpp
        ${_fx_backend}/ImageIO/CryptomatteNames.cpp
        ${_fx_backend}/ImageIO/CryptomatteNames.h
        ${_fx_backend}/Effects/Channels/LayerTap.h
        ${_fx_backend}/Effects/Catalog/Library/SampleFilterChoice.h
        ${_fx_backend}/Effects/Warp/CornerPin.cpp
        ${_fx_backend}/Effects/Warp/CornerPin.h
        ${_fx_backend}/Effects/Warp/WarpParameters.h
        ${_fx_backend}/Effects/Warp/WarpGrid.cpp
        ${_fx_backend}/Effects/Warp/WarpGrid.h
        ${_fx_backend}/Effects/Warp/WarpMesh.cpp
        ${_fx_backend}/Effects/Warp/WarpMesh.h
        ${_fx_backend}/Effects/Warp/WarpProgram.cpp
        ${_fx_backend}/Effects/Warp/WarpProgram.h
        ${_fx_backend}/Geometry/LensModel.h
        ${_fx_backend}/Effects/Kernels/SamplingKernels.cpp
        ${_fx_backend}/Effects/Kernels/SamplingKernels.h
        ${_fx_backend}/Effects/Kernels/WarpKernels.cpp
        ${_fx_backend}/Effects/Kernels/WarpKernels.h
        ${_fx_backend}/Effects/Catalog/Library/MaskEffects.cpp
        ${_fx_backend}/Effects/Catalog/Library/KeyingEffects.cpp
        ${_fx_backend}/Effects/Catalog/Library/OverlayEffects.cpp
        ${_fx_backend}/Effects/Catalog/Library/TransitionEffects.cpp
        ${_fx_backend}/Effects/Catalog/Library/Scene3DEffects.cpp
        ${_fx_backend}/Effects/Catalog/Library/SimulationEffects.cpp
        ${_fx_backend}/Effects/Catalog/Library/SubnetEffects.cpp
        ${_fx_backend}/Effects/Catalog/Library/TextEffects.cpp
        ${_fx_backend}/Effects/Catalog/Library/CreditEffects.cpp
        ${_fx_backend}/Effects/Catalog/TextValues.h
        # Text: distance fields of glyphs, layout, parameters of the kernel
        ${_fx_backend}/Text/GlyphField.cpp
        ${_fx_backend}/Text/GlyphField.h
        ${_fx_backend}/Text/TextLayout.cpp
        ${_fx_backend}/Text/TextLayout.h
        ${_fx_backend}/Text/TextOutlines.cpp
        ${_fx_backend}/Text/TextOutlines.h
        ${_fx_backend}/Text/CreditRoll.cpp
        ${_fx_backend}/Text/TextFields.cpp
        ${_fx_backend}/Text/TextProgram.cpp
        ${_fx_backend}/Text/TextProgram.h
        ${_fx_backend}/Text/TextSetting.cpp
        ${_fx_backend}/Text/TextSetting.h
        # Kernels: CPU reference of the compute kernels and pass builders
        ${_fx_backend}/Effects/Kernels/KernelFrame.h
        ${_fx_backend}/Effects/Kernels/MergeKernel.cpp
        ${_fx_backend}/Effects/Kernels/MergeKernel.h
        ${_fx_backend}/Effects/Kernels/GlowKernels.cpp
        ${_fx_backend}/Effects/Kernels/GlowKernels.h
        ${_fx_backend}/Effects/Kernels/GlowBuilder.cpp
        ${_fx_backend}/Effects/Kernels/GlowBuilder.h
        ${_fx_backend}/Effects/Kernels/LensFlare.cpp
        ${_fx_backend}/Effects/Kernels/LensFlare.h
        ${_fx_backend}/Effects/Kernels/KeyingKernels.cpp
        ${_fx_backend}/Effects/Kernels/KeyingKernels.h
        ${_fx_backend}/Effects/Kernels/KeyingBuilder.cpp
        ${_fx_backend}/Effects/Kernels/KeyingBuilder.h
        ${_fx_backend}/Effects/Kernels/MaskKernels.cpp
        ${_fx_backend}/Effects/Kernels/MaskKernels.h
        ${_fx_backend}/Effects/Kernels/MaskOffset.cpp
        ${_fx_backend}/Effects/Kernels/MaskOffset.h
        ${_fx_backend}/Effects/Kernels/OpticalFlow.cpp
        ${_fx_backend}/Effects/Kernels/OpticalFlow.h
        ${_fx_backend}/Effects/Kernels/VectorBlur.cpp
        ${_fx_backend}/Effects/Kernels/VectorBlur.h
        ${_fx_backend}/Effects/Kernels/MaskPathProgram.cpp
        ${_fx_backend}/Effects/Kernels/MaskPathProgram.h
        ${_fx_backend}/Effects/Kernels/PixelMathKernel.cpp
        ${_fx_backend}/Effects/Kernels/PixelMathKernel.h
        # Mask: Bézier shapes; History: names of graph edits
        ${_fx_backend}/Effects/Roto/BezierPath.cpp
        ${_fx_backend}/Effects/Roto/BezierPath.h
        ${_fx_backend}/Effects/History/GraphEditName.cpp
        ${_fx_backend}/Effects/History/GraphEditName.h
        # Stack: instances -> chain of compute passes (+ CPU reference)
        ${_fx_backend}/Effects/Stack/ParameterLinks.cpp
        ${_fx_backend}/Effects/Stack/ParameterLinks.h
        ${_fx_backend}/Effects/Stack/EffectStack.cpp
        ${_fx_backend}/Effects/Stack/EffectStack.h
        # Templates: titles, lower thirds, split screens ... as ready graphs
        ${_fx_backend}/Effects/Templates/GraphWriter.cpp
        ${_fx_backend}/Effects/Templates/GraphWriter.h
        ${_fx_backend}/Effects/Templates/LayoutTemplates.cpp
        ${_fx_backend}/Effects/Templates/OverlayTemplates.cpp
        ${_fx_backend}/Effects/Templates/TemplateParts.cpp
        ${_fx_backend}/Effects/Templates/CinemaTemplates.cpp
        ${_fx_backend}/Effects/Templates/DocumentaryScenes.cpp
        ${_fx_backend}/Effects/Templates/SciFiTemplates.cpp
        ${_fx_backend}/Effects/Templates/MusicTemplates.cpp
        ${_fx_backend}/Effects/Templates/HeroTemplates.cpp
        ${_fx_backend}/Effects/Templates/WaterTemplates.cpp
        ${_fx_backend}/Effects/Templates/ShowcaseTemplates.cpp
        ${_fx_backend}/Effects/Templates/StackTemplates.cpp
        ${_fx_backend}/Effects/Templates/TitleSection.cpp
        ${_fx_backend}/Effects/Templates/TitleSection.h
        ${_fx_backend}/Effects/Templates/StackTemplates.h
        ${_fx_backend}/Effects/Templates/TemplateGraphs.h
        ${_fx_backend}/Effects/Templates/TitleTemplates.cpp
        ${_fx_backend}/Captions/CaptionPicture.cpp
        ${_fx_backend}/Captions/CaptionPicture.h
        ${_fx_backend}/Effects/Stack/AlphaState.cpp
        ${_fx_backend}/Effects/Stack/AlphaState.h
        ${_fx_backend}/Effects/Stack/EffectChain.cpp
        ${_fx_backend}/Effects/Stack/EffectChain.h
        ${_fx_backend}/Effects/Stack/MatteRequest.h
        ${_fx_backend}/Effects/Stack/PlateRequest.h
        ${_fx_backend}/Effects/Stack/CameraBakeHistory.cpp
        ${_fx_backend}/Effects/Stack/NodeView.cpp
        ${_fx_backend}/Files/FileStamps.cpp
        ${_fx_backend}/Files/FileStamps.h
        ${_fx_backend}/Effects/Stack/SimulationGraph.cpp
        ${_fx_backend}/Effects/Stack/SubnetGraph.cpp
        ${_fx_backend}/Effects/Stack/SimulationGraph.h
        ${_fx_backend}/Effects/Stack/SubnetGraph.h
        ${_fx_backend}/Effects/Stack/TrackSource.cpp
        ${_fx_backend}/Effects/Stack/NodeView.h
        ${_fx_backend}/Effects/Stack/CameraBakeHistory.h
        ${_fx_backend}/Effects/Stack/EffectKeyframes.cpp
        ${_fx_backend}/Effects/Stack/EffectKeyframes.h
        ${_fx_backend}/Effects/Stack/MathCurve.cpp
        ${_fx_backend}/Effects/Stack/MathCurve.h
        # Grading: primary correction, its colour ops, the clip grade stage,
        # the viewer comparison and saved looks
        ${_fx_backend}/Effects/Grading/ColorCorrection.cpp
        ${_fx_backend}/Effects/Grading/ColorCorrection.h
        ${_fx_backend}/Effects/Grading/ColorGrade.cpp
        ${_fx_backend}/Effects/Grading/ColorGrade.h
        ${_fx_backend}/Effects/Grading/GradeCompare.cpp
        ${_fx_backend}/Effects/Grading/GradeCompare.h
        ${_fx_backend}/Effects/Grading/GradeCurves.cpp
        ${_fx_backend}/Effects/Grading/GradeCurves.h
        ${_fx_backend}/Effects/Grading/GradeFrame.h
        ${_fx_backend}/Effects/Grading/GradeQualifier.cpp
        ${_fx_backend}/Effects/Grading/GradeQualifier.h
        ${_fx_backend}/Effects/Grading/GradeWindow.cpp
        ${_fx_backend}/Effects/Grading/GradeWindow.h
        ${_fx_backend}/Effects/Grading/ShotMatch.cpp
        ${_fx_backend}/Effects/Grading/ShotMatch.h
        ${_fx_backend}/Effects/Kernels/GradeKernels.cpp
        ${_fx_backend}/Effects/Kernels/GradeKernels.h
        ${_fx_backend}/Color/CubeLut.cpp
        ${_fx_backend}/Color/CubeLut.h
        ${_fx_backend}/Effects/Grading/GradeKeys.cpp
        ${_fx_backend}/Effects/Grading/GradeKeys.h
        ${_fx_backend}/Effects/Grading/GradeLooks.cpp
        ${_fx_backend}/Effects/Grading/GradeLooks.h
        ${_fx_backend}/Effects/Grading/WorkingEffectOps.cpp
        ${_fx_backend}/Effects/Grading/WorkingEffectOps.h
        # Composition: layers of one frame (clip stages, dissolve, canvas)
        ${_fx_backend}/Effects/Composition/CompositionLayer.cpp
        ${_fx_backend}/Effects/Composition/CompositionLayer.h
        ${_fx_backend}/Effects/Composition/ContactSheet.cpp
        ${_fx_backend}/Effects/Composition/ContactSheet.h
        ${_fx_backend}/Effects/Composition/FrameComposition.cpp
        ${_fx_backend}/Effects/Composition/LayerLook.cpp
        ${_fx_backend}/Effects/Composition/LayerLook.h
        ${_fx_backend}/Effects/Composition/CompositionPlan.cpp
        ${_fx_backend}/Effects/Composition/CompositionPlan.h
        ${_fx_backend}/Effects/Composition/CompositionProgram.cpp
        ${_fx_backend}/Effects/Composition/CompositionProgram.h
        ${_fx_backend}/Effects/Composition/FrameComposition.h
        ${_fx_backend}/Effects/Composition/TransitionProgram.cpp
        ${_fx_backend}/Effects/Composition/TransitionProgram.h
        ${_fx_backend}/Effects/Composition/PixelRegion.h)

# --- backend/ImageRendering: CPU image paths, channel views ----------------
set(FX_IMAGE_RENDERING_SOURCES
        ${_fx_backend}/ImageRendering/ChannelView.cpp
        ${_fx_backend}/ImageRendering/ChannelView.h
        ${_fx_backend}/ImageRendering/CpuVideoFrameRenderer.cpp
        ${_fx_backend}/ImageRendering/CpuVideoFrameRenderer.h
        ${_fx_backend}/ImageRendering/ViewerTransform.cpp
        ${_fx_backend}/ImageRendering/ViewerTransform.h)

# --- backend/Matting: AI mattes (ncnn, the only module that uses it) ---------
set(FX_MATTING_SOURCES
        ${_fx_backend}/Matting/MatteEngine.cpp
        ${_fx_backend}/Matting/MatteEngine.h
        ${_fx_backend}/Matting/MatteNetwork.cpp
        ${_fx_backend}/Matting/MatteNetwork.h)

# --- backend/FrameAnalysis, Keying: what workers find in the footage --------
# AI mattes and temporal clean plates: queue, cache, prefetch.
set(FX_FRAME_ANALYSIS_SOURCES
        ${_fx_backend}/FrameAnalysis/AnalysisRequest.cpp
        ${_fx_backend}/FrameAnalysis/AnalysisRequest.h
        ${_fx_backend}/FrameAnalysis/AnalysisSource.cpp
        ${_fx_backend}/FrameAnalysis/AnalysisSource.h
        ${_fx_backend}/FrameAnalysis/FootageMask.cpp
        ${_fx_backend}/FrameAnalysis/FootageMask.h
        ${_fx_backend}/FrameAnalysis/FootageReaders.cpp
        ${_fx_backend}/FrameAnalysis/FootageReaders.h
        ${_fx_backend}/FrameAnalysis/FrameAnalyses.cpp
        ${_fx_backend}/FrameAnalysis/FrameAnalyses.h
        ${_fx_backend}/FrameAnalysis/MatteAnalysis.cpp
        ${_fx_backend}/FrameAnalysis/MatteAnalysis.h
        ${_fx_backend}/FrameAnalysis/PlateAnalysis.cpp
        ${_fx_backend}/FrameAnalysis/PlateAnalysis.h
        ${_fx_backend}/Keying/TemporalPlate.cpp
        ${_fx_backend}/Keying/TemporalPlate.h)

# --- backend/RenderCore: Vulkan resources and pipelines ---------------------
set(FX_RENDERCORE_SOURCES
        # Device: the one VkDevice, runtime GLSL compiler
        ${_fx_backend}/RenderCore/Device/DriverGuard.h
        ${_fx_backend}/RenderCore/Device/GpuWatch.h
        ${_fx_backend}/RenderCore/Device/VulkanContext.cpp
        ${_fx_backend}/RenderCore/Device/VulkanContext.h
        ${_fx_backend}/RenderCore/Device/GpuTimer.cpp
        ${_fx_backend}/RenderCore/Device/GpuTimer.h
        ${_fx_backend}/RenderCore/Device/VulkanShaderCompiler.cpp
        ${_fx_backend}/RenderCore/Device/VulkanShaderCompiler.h
        # Frames: Vulkan-free frame descriptors, allocator, host frame pool
        ${_fx_backend}/RenderCore/Frames/VideoFrameDescriptor.h
        ${_fx_backend}/RenderCore/Frames/VideoFrameProcessing.h
        ${_fx_backend}/RenderCore/Frames/FrameBufferAllocator.h
        ${_fx_backend}/RenderCore/Frames/StoredFrame.h
        ${_fx_backend}/RenderCore/Frames/VulkanHostFramePool.cpp
        ${_fx_backend}/RenderCore/Frames/VulkanHostFramePool.h
        # Upload: worker that converts frames into GPU images
        ${_fx_backend}/RenderCore/Upload/VulkanFrameUploader.cpp
        ${_fx_backend}/RenderCore/Upload/VulkanFrameUploader.h
        ${_fx_backend}/RenderCore/Upload/VideoConvertSetup.cpp
        ${_fx_backend}/RenderCore/Upload/VideoConvertSetup.h
        # Color: LUT images and OCIO shader resources
        ${_fx_backend}/RenderCore/Color/VulkanColorLut.cpp
        ${_fx_backend}/RenderCore/Color/VulkanColorLut.h
        ${_fx_backend}/RenderCore/Color/VulkanColorStages.cpp
        ${_fx_backend}/RenderCore/Color/VulkanColorStages.h
        # Effects: effect chains as compute dispatches
        ${_fx_backend}/RenderCore/Effects/VulkanEffectProcessor.cpp
        ${_fx_backend}/RenderCore/Effects/VulkanEffectProcessor.h
        ${_fx_backend}/RenderCore/Effects/VulkanMaskCache.cpp
        ${_fx_backend}/RenderCore/Effects/VulkanMaskCache.h
        # Display: viewport window and process-wide viewer settings
        ${_fx_backend}/RenderCore/Display/VulkanScopeMeter.cpp
        ${_fx_backend}/RenderCore/Display/VulkanScopeMeter.h
        ${_fx_backend}/RenderCore/Display/VulkanVideoWindow.cpp
        ${_fx_backend}/RenderCore/Display/VulkanVideoWindow.h
        ${_fx_backend}/RenderCore/Display/ScreenLight.cpp
        ${_fx_backend}/RenderCore/Display/ScreenLight.h
        ${_fx_backend}/RenderCore/Display/VulkanVideoSettings.cpp
        ${_fx_backend}/RenderCore/Display/VulkanVideoSettings.h)
# Deep: pictures with any number of samples per pixel, as compute passes.
# Scene3D: offscreen 3D renderer (picture and layers) and the host source
# of Render 3D pictures (evaluate, cache, render). Needs FX_SCENE3D_SOURCES.
set(FX_RENDERCORE_SCENE3D_SOURCES
        ${_fx_backend}/OpenFx/Host/OfxProperties.cpp
        ${_fx_backend}/OpenFx/Host/OfxProperties.h
        ${_fx_backend}/OpenFx/Host/OfxObjects.h
        ${_fx_backend}/OpenFx/Host/OfxSuites.cpp
        ${_fx_backend}/OpenFx/Host/OfxSuites.h
        ${_fx_backend}/OpenFx/Host/OfxBinary.cpp
        ${_fx_backend}/OpenFx/Host/OfxBinary.h
        ${_fx_backend}/OpenFx/Host/OfxInstance.cpp
        ${_fx_backend}/OpenFx/Host/OfxInstance.h
        ${_fx_backend}/OpenFx/OfxFrames.cpp
        ${_fx_backend}/OpenFx/OfxFrames.h
        ${_fx_backend}/OpenFx/OfxRenderer.cpp
        ${_fx_backend}/OpenFx/OfxRenderer.h
        ${_fx_backend}/OpenFx/OfxEffect.cpp
        ${_fx_backend}/OpenFx/OfxEffect.h
        ${_fx_backend}/OpenFx/OfxLibrary.cpp
        ${_fx_backend}/OpenFx/OfxLibrary.h
        ${_fx_backend}/RenderCore/Frames/DeviceReadback.cpp
        ${_fx_backend}/RenderCore/Frames/DeviceReadback.h
        ${_fx_backend}/RenderCore/Deep/DeepBuffers.cpp
        ${_fx_backend}/RenderCore/Deep/DeepBuffers.h
        ${_fx_backend}/RenderCore/Deep/DeepCompositor.cpp
        ${_fx_backend}/RenderCore/Deep/DeepCompositor.h
        ${FX_DEEP_SOURCES}
        ${_fx_backend}/RenderCore/Compute/ComputePrograms.cpp
        ${_fx_backend}/RenderCore/Compute/ComputePrograms.h
        ${_fx_backend}/RenderCore/Particles/ParticleSolver.cpp
        ${_fx_backend}/RenderCore/Particles/ParticleSolver.h
        ${_fx_backend}/RenderCore/Particles/ParticleSplats.cpp
        ${_fx_backend}/RenderCore/Particles/ParticleSplats.h
        ${_fx_backend}/RenderCore/Particles/ParticlePager.cpp
        ${_fx_backend}/RenderCore/Particles/ParticlePager.h
        ${_fx_backend}/RenderCore/Particles/ParticleStore.cpp
        ${_fx_backend}/RenderCore/Particles/ParticleStore.h
        ${_fx_backend}/RenderCore/Deformable/DeformerSolver.cpp
        ${_fx_backend}/RenderCore/Deformable/DeformerSolver.h
        ${_fx_backend}/RenderCore/Deformable/DeformerState.h
        ${_fx_backend}/Simulation/Deformable/DeformableSkin.cpp
        ${_fx_backend}/Simulation/Deformable/DeformableSkin.h
        ${_fx_backend}/RenderCore/Liquid/LiquidMesher.cpp
        ${_fx_backend}/RenderCore/Liquid/Whitewater.cpp
        ${_fx_backend}/RenderCore/Granular/GranularSolver.cpp
        ${_fx_backend}/RenderCore/Simulation/SimulationMeshCache.cpp
        ${_fx_backend}/RenderCore/Simulation/SimulationMeshCache.h
        ${_fx_backend}/RenderCore/Liquid/LiquidMesher.h
        ${_fx_backend}/RenderCore/Liquid/OceanWaves.cpp
        ${_fx_backend}/RenderCore/Liquid/OceanWaves.h
        ${_fx_backend}/RenderCore/Liquid/Whitewater.h
        ${_fx_backend}/RenderCore/Granular/GranularSolver.h
        ${_fx_backend}/RenderCore/Granular/GrainState.h
        ${_fx_backend}/RenderCore/Liquid/LiquidSolver.cpp
        ${_fx_backend}/RenderCore/Liquid/LiquidSolver.h
        ${_fx_backend}/RenderCore/Liquid/LiquidState.h
        ${_fx_backend}/Simulation/SimulationMeshes.h
        ${_fx_backend}/RenderCore/Simulation/SimulationTables.cpp
        ${_fx_backend}/RenderCore/Simulation/SimulationTables.h
        ${_fx_backend}/RenderCore/Volumes/VolumeBricks.cpp
        ${_fx_backend}/RenderCore/Volumes/VolumeBricks.h
        ${_fx_backend}/RenderCore/Volumes/VolumeSolver.cpp
        ${_fx_backend}/RenderCore/Volumes/VolumeSolver.h
        ${_fx_backend}/RenderCore/Volumes/VolumeState.h
        ${_fx_backend}/RenderCore/Simulation/SimulationSolver.cpp
        ${_fx_backend}/RenderCore/Simulation/SimulationSolver.h
        ${_fx_backend}/RenderCore/Simulation/BodyProbe.cpp
        ${_fx_backend}/RenderCore/Simulation/BodyProbe.h
        ${_fx_backend}/RenderCore/Simulation/SimulationMatter.cpp
        ${_fx_backend}/RenderCore/Simulation/SimulationMatter.h
        ${_fx_backend}/RenderCore/Simulation/SimulationPainter.cpp
        ${_fx_backend}/RenderCore/Simulation/SimulationPainter.h
        ${_fx_backend}/RenderCore/Simulation/SimulationStates.cpp
        ${_fx_backend}/RenderCore/Simulation/SimulationStates.h
        ${_fx_backend}/Simulation/SurfaceSequence.cpp
        ${_fx_backend}/Simulation/SurfaceSequence.h
        ${_fx_backend}/Simulation/VolumeFile.cpp
        ${_fx_backend}/Simulation/VolumeFile.h
        ${_fx_backend}/Simulation/PackedArrays.cpp
        ${_fx_backend}/Simulation/PackedArrays.h
        ${_fx_backend}/Simulation/SimulationFile.cpp
        ${_fx_backend}/Simulation/SimulationFile.h
        ${_fx_backend}/Simulation/BakedFrames.cpp
        ${_fx_backend}/Simulation/BakedFrames.h
        ${_fx_backend}/Simulation/ContainerBake.h
        ${_fx_backend}/Simulation/SimulationStore.cpp
        ${_fx_backend}/Simulation/SimulationStore.h
        ${_fx_backend}/Simulation/Rigid/RigidFiles.cpp
        ${_fx_backend}/Simulation/Rigid/RigidFiles.h
        ${_fx_backend}/Simulation/Rigid/RigidSolver.cpp
        ${_fx_backend}/Simulation/Rigid/RigidSolver.h
        ${_fx_backend}/Scene3D/Render/RayTree.cpp
        ${_fx_backend}/Scene3D/Render/RayTree.h
        ${_fx_backend}/Scene3D/Render/PathScene.cpp
        ${_fx_backend}/Scene3D/Render/PathScene.h
        ${_fx_backend}/RenderCore/PathTracing/RayStructures.cpp
        ${_fx_backend}/RenderCore/PathTracing/RayStructures.h
        ${_fx_backend}/RenderCore/PathTracing/PathPipelines.cpp
        ${_fx_backend}/RenderCore/PathTracing/PathPipelines.h
        ${_fx_backend}/RenderCore/PathTracing/PathRender.cpp
        ${_fx_backend}/RenderCore/PathTracing/PathRender.h
        ${_fx_backend}/RenderCore/PathTracing/PathTracer.cpp
        ${_fx_backend}/RenderCore/PathTracing/PathTracer.h
        ${_fx_backend}/RenderCore/Scene3D/SceneGpu.cpp
        ${_fx_backend}/RenderCore/Scene3D/SceneGpu.h
        ${_fx_backend}/RenderCore/Scene3D/SceneImagePool.cpp
        ${_fx_backend}/RenderCore/Scene3D/SceneImagePool.h
        ${_fx_backend}/RenderCore/Scene3D/SceneMeshCache.cpp
        ${_fx_backend}/RenderCore/Scene3D/SceneMeshCache.h
        ${_fx_backend}/RenderCore/Scene3D/ScenePipelines.cpp
        ${_fx_backend}/RenderCore/Scene3D/ScenePipelines.h
        ${_fx_backend}/RenderCore/Scene3D/SceneTextureCache.cpp
        ${_fx_backend}/RenderCore/Scene3D/SceneTextureCache.h
        ${_fx_backend}/RenderCore/Scene3D/VulkanSceneRenderer.cpp
        ${_fx_backend}/RenderCore/Scene3D/VulkanSceneRenderer.h
        ${_fx_backend}/RenderCore/Scene3D/SceneFootage.h
        ${_fx_backend}/RenderCore/Scene3D/ScenePictureRenderer.h
        ${_fx_backend}/RenderCore/Scene3D/SceneFilePictures.cpp
        ${_fx_backend}/RenderCore/Scene3D/SceneFilePictures.h
        ${_fx_backend}/RenderCore/Scene3D/SceneFrameSource.cpp
        ${_fx_backend}/RenderCore/Scene3D/SceneFrameSource.h)

# --- backend/Viewer: decoding and delivery of video frames ------------------
set(FX_VIEWER_SOURCES
        # Proxy: half-size intra copies of the media
        ${_fx_backend}/Proxy/ProxyFile.cpp
        ${_fx_backend}/Proxy/ProxyFile.h
        ${_fx_backend}/Proxy/ProxyTranscoder.cpp
        ${_fx_backend}/Proxy/ProxyTranscoder.h
        # Decode: container probe, frame-exact stream decoder (hardware or
        # software), decoder thread with prefetch queue and GOP cache
        ${_fx_backend}/Viewer/Decode/VideoProbe.cpp
        ${_fx_backend}/Viewer/Decode/VideoProbe.h
        ${_fx_backend}/Viewer/Decode/FrameMemory.cpp
        ${_fx_backend}/Viewer/Decode/FrameMemory.h
        ${_fx_backend}/Viewer/Decode/HardwareDecoding.cpp
        ${_fx_backend}/Viewer/Decode/HardwareDecoding.h
        ${_fx_backend}/Viewer/Decode/FrameStream.h
        ${_fx_backend}/Viewer/Decode/SequenceStream.cpp
        ${_fx_backend}/Viewer/Decode/SequenceStream.h
        ${_fx_backend}/Viewer/Decode/VideoStreamDecoder.cpp
        ${_fx_backend}/Viewer/Decode/DecodeResolution.cpp
        ${_fx_backend}/Viewer/Decode/DecodeResolution.h
        ${_fx_backend}/Viewer/Decode/BackgroundDecoder.cpp
        ${_fx_backend}/Viewer/Decode/BackgroundDecoder.h
        ${_fx_backend}/Viewer/Decode/VideoStreamDecoder.h
        ${_fx_backend}/Viewer/Decode/GopCache.h
        ${_fx_backend}/Viewer/Decode/QuickTimeAlpha.cpp
        ${_fx_backend}/Viewer/Decode/QuickTimeAlpha.h
        ${_fx_backend}/Viewer/Decode/FFmpegVideoDecoder.cpp
        ${_fx_backend}/Viewer/Decode/FFmpegVideoDecoder.h
        ${_fx_backend}/Viewer/Decode/DecodedFrameQueue.h
        # Display: widget shell of the GPU viewer
        ${_fx_backend}/Viewer/Display/VulkanVideoViewer.cpp
        ${_fx_backend}/Viewer/Display/VulkanVideoViewer.h)

# --- backend/Export ---------------------------------------------------------
# Format + Encode: codec rules and the FFmpeg writers (no Vulkan).
set(FX_EXPORT_ENCODE_SOURCES
        ${FX_AUDIO_SPATIAL_SOURCES}
        ${_fx_backend}/Export/Encode/FFmpegAudioTrack.cpp
        ${_fx_backend}/Export/Encode/FFmpegAudioTrack.h
        ${_fx_backend}/Export/Format/ExportFormat.cpp
        ${_fx_backend}/Export/Format/ExportFormat.h
        ${_fx_backend}/Export/Format/ExportLayer.h
        ${_fx_backend}/Export/Format/ExportPixelLayout.h
        ${_fx_backend}/Export/Encode/CudaFrameImport.cpp
        ${_fx_backend}/Export/Encode/CudaFrameImport.h
        ${_fx_backend}/Export/Encode/FFmpegVideoEncoder.cpp
        ${_fx_backend}/Export/Encode/FFmpegVideoEncoder.h
        ${_fx_backend}/Export/Encode/VideoEncoder.h
        ${_fx_backend}/Export/Encode/FFmpegCaptionStream.cpp
        ${_fx_backend}/Export/Encode/FFmpegCaptionStream.h
        ${_fx_backend}/Captions/TimedText.h
        ${_fx_backend}/Export/Encode/MxfChannelLabels.cpp
        ${_fx_backend}/Export/Encode/MxfChannelLabels.h)
# Audio: the audio-only files (WAV, ADM, AIFF here, the rest by FFmpeg) and the
# export of mix and stems on its worker thread.
set(FX_EXPORT_AUDIO_SOURCES
        ${_fx_backend}/Export/Format/AudioExportFormat.cpp
        ${_fx_backend}/Export/Format/AudioExportFormat.h
        ${_fx_backend}/Export/Audio/AdmDocument.cpp
        ${_fx_backend}/Export/Audio/AdmDocument.h
        ${_fx_backend}/Export/Audio/MasterMetadata.cpp
        ${_fx_backend}/Export/Audio/MasterMetadata.h
        ${_fx_backend}/Export/Audio/LoudnessNormalizer.cpp
        ${_fx_backend}/Export/Audio/LoudnessNormalizer.h
        ${_fx_backend}/Export/Encode/AudioFileEncoder.cpp
        ${_fx_backend}/Export/Encode/AudioFileEncoder.h
        ${_fx_backend}/Export/Encode/PcmFileWriter.cpp
        ${_fx_backend}/Export/Encode/PcmFileWriter.h
        ${_fx_backend}/Export/Encode/FFmpegAudioEncoder.cpp
        ${_fx_backend}/Export/Encode/FFmpegAudioEncoder.h
        ${_fx_backend}/Export/Audio/AudioExportJob.cpp
        ${_fx_backend}/Export/Audio/AudioExportJob.h)
# Render: the export colour/effect chain on the GPU, and on the CPU without one.
set(FX_EXPORT_RENDER_SOURCES
        ${FX_CONCURRENCY_SOURCES}
        ${_fx_backend}/Export/Render/ExportMemory.cpp
        ${_fx_backend}/Export/Render/ExportMemory.h
        ${_fx_backend}/Export/Render/CpuExportRenderer.cpp
        ${_fx_backend}/Export/Render/CpuExportRenderer.h
        ${_fx_backend}/Export/Render/ExportPictureRenderer.cpp
        ${_fx_backend}/Export/Render/ExportPictureRenderer.h
        ${_fx_backend}/Export/Render/VulkanExportRenderer.cpp
        ${_fx_backend}/Export/Render/VulkanExportRenderer.h)
# Pipeline: decode, render and encode at the same time.
set(FX_EXPORT_PIPELINE_SOURCES
        ${_fx_backend}/Captions/CaptionText.cpp
        ${_fx_backend}/Captions/CaptionText.h
        ${_fx_backend}/Export/Encode/ExrSequenceWriter.cpp
        ${_fx_backend}/Export/Encode/ExrSequenceWriter.h
        ${_fx_backend}/Export/Encode/PartedVideoEncoder.cpp
        ${_fx_backend}/Export/Encode/PartedVideoEncoder.h
        ${_fx_backend}/Export/Pipeline/ExportPipeline.cpp
        ${_fx_backend}/Export/Pipeline/ExportPipeline.h)

# --- backend/Captions: subtitle files and streams (the captions of a timeline
# belong to its model, their picture to the effects) --------------------------
set(FX_CAPTION_SOURCES
        ${_fx_backend}/Captions/TimedText.h
        ${_fx_backend}/Captions/CaptionText.cpp
        ${_fx_backend}/Captions/CaptionText.h
        ${_fx_backend}/Captions/Cea708Decoder.cpp
        ${_fx_backend}/Captions/Cea708Decoder.h
        ${_fx_backend}/Captions/CaptionReader.cpp
        ${_fx_backend}/Captions/CaptionReader.h)

set(FX_BACKEND_SOURCES
        ${FX_CAPTION_SOURCES}
        ${FX_MEMORY_SOURCES}
        ${FX_TIME_SOURCES}
        ${FX_PROFILING_SOURCES}
        ${FX_DIAGNOSTICS_SOURCES}
        ${FX_CONFORM_SOURCES}
        ${FX_VIDEO_OUTPUT_SOURCES}
        ${FX_CONTROL_SURFACE_SOURCES}
        ${FX_AUDIO_SOURCES}
        ${FX_COLOR_SOURCES}
        ${FX_EFFECTS_SOURCES}
        ${FX_MATTING_SOURCES}
        ${FX_FRAME_ANALYSIS_SOURCES}
        ${FX_SCENE3D_SOURCES}
        ${FX_IMAGE_IO_SOURCES}
        ${FX_RENDERCORE_SCENE3D_SOURCES}
        ${FX_IMAGE_RENDERING_SOURCES}
        ${FX_RENDERCORE_SOURCES}
        ${FX_VIEWER_SOURCES}
        ${FX_EXPORT_ENCODE_SOURCES}
        ${FX_EXPORT_AUDIO_SOURCES}
        ${FX_EXPORT_RENDER_SOURCES}
        ${FX_EXPORT_PIPELINE_SOURCES}
        ${FX_TRACKING_SOURCES})

# --- frontend/App -----------------------------------------------------------
# Timeline data model without widgets (also used by model-only tests).
set(FX_TIMELINE_MODEL_SOURCES
        ${_fx_backend}/Captions/CaptionTrack.cpp
        ${_fx_backend}/Captions/CaptionTrack.h
        ${_fx_backend}/Captions/TimedText.h
        ${_fx_frontend}/App/Timeline/TimelineEdits.cpp
        ${_fx_frontend}/App/Timeline/TimelineEdits.h
        ${_fx_frontend}/App/Timeline/TimelineLanes.cpp
        ${_fx_frontend}/App/Timeline/TimelineLanes.h
        ${_fx_frontend}/App/Timeline/TimelineModel.cpp
        ${_fx_frontend}/App/Timeline/TimelineModelEdit.h
        ${_fx_frontend}/App/Timeline/TimelineModelRetime.cpp
        ${_fx_frontend}/App/Timeline/ClipRetimeOrigin.h
        ${_fx_frontend}/App/Timeline/CaptionLane.cpp
        ${_fx_frontend}/App/Timeline/CaptionLane.h
        ${_fx_frontend}/App/Timeline/TimelineTrack.h
        ${_fx_frontend}/App/Timeline/TrackPairing.cpp
        ${_fx_frontend}/App/Timeline/TrackPairing.h
        ${_fx_frontend}/App/Timeline/TimelineScale.h
        ${_fx_frontend}/App/Timeline/VisualRowMap.cpp
        ${_fx_frontend}/App/Timeline/VisualRowMap.h
        ${_fx_frontend}/App/Timeline/TimelineEffectRules.cpp
        ${_fx_frontend}/App/Timeline/TimelineModel.h
        ${_fx_frontend}/App/Timeline/TimelineModelMulticam.cpp
        ${_fx_frontend}/App/Timeline/TimelineSelection.cpp
        ${_fx_frontend}/App/Timeline/ClipSet.cpp
        ${_fx_frontend}/App/Timeline/ClipSet.h
        ${_fx_frontend}/App/Timeline/Tools/TimelineSnapEngine.cpp
        ${_fx_frontend}/App/Timeline/Tools/TimelineSnapEngine.h)
# The project form of clips and tracks, also of copied ones.
set(FX_TIMELINE_JSON_SOURCES
        ${_fx_frontend}/App/Timeline/ClipboardData.cpp
        ${_fx_frontend}/App/Timeline/ClipboardData.h
        ${_fx_frontend}/App/Timeline/TimelineJson.cpp
        ${_fx_frontend}/App/Timeline/TimelineJson.h
        ${_fx_frontend}/App/Timeline/TimelineMarkerJson.cpp
        ${_fx_frontend}/App/Timeline/TimelineMarkerJson.h)
# Undo and redo of the timeline; needs the model, the effects and the audio mix.
set(FX_TIMELINE_HISTORY_SOURCES
        ${_fx_frontend}/App/Timeline/TimelineChange.cpp
        ${_fx_frontend}/App/Timeline/TimelineChange.h
        ${_fx_frontend}/App/Timeline/TimelineHistory.cpp
        ${_fx_frontend}/App/Timeline/TimelineHistory.h)
# Project processing without widgets: grade + stack + audio mix, composition.
set(FX_PROJECT_PROCESSING_SOURCES
        ${_fx_frontend}/App/Project/TimelineProcessing.cpp
        ${_fx_frontend}/App/Project/TimelineProcessing.h
        ${_fx_frontend}/App/Project/TimelineComposer.cpp
        ${_fx_frontend}/App/Project/TimelineComposer.h)
set(FX_FRONTEND_SOURCES
        ${FX_TIMELINE_MODEL_SOURCES}
        ${FX_TIMELINE_JSON_SOURCES}
        ${FX_TIMELINE_HISTORY_SOURCES}
        ${_fx_frontend}/App/Timeline/TimelineView.cpp
        ${_fx_frontend}/App/Timeline/TimelineView.h
        ${_fx_frontend}/App/Timeline/TrackHeaders.cpp
        ${_fx_frontend}/App/Timeline/TrackHeaders.h
        ${FX_PROJECT_PROCESSING_SOURCES}
        ${_fx_frontend}/App/MainWindow.cpp
        ${_fx_frontend}/App/MainWindow.h
        # Camera Tracker (2D) and (3D): results into the graph, analysis
        # panels, controllers (background workers), viewer overlays.
        ${_fx_frontend}/App/Tracking/CameraTrackOverlay.cpp
        ${_fx_frontend}/App/Tracking/CameraTrackOverlay.h
        ${_fx_frontend}/App/Simulation/SimulationBaker.cpp
        ${_fx_frontend}/App/Simulation/SimulationBaker.h
        ${_fx_frontend}/App/Simulation/SimulationController.cpp
        ${_fx_frontend}/App/Simulation/SimulationController.h
        ${_fx_frontend}/App/Simulation/LifeCurvePanel.cpp
        ${_fx_frontend}/App/Simulation/LifeCurvePanel.h
        ${_fx_frontend}/App/Simulation/LifeCurvePlot.cpp
        ${_fx_frontend}/App/Simulation/LifeCurvePlot.h
        ${_fx_frontend}/App/Simulation/SimulationPanel.cpp
        ${_fx_frontend}/App/Simulation/SimulationPanel.h
        ${_fx_frontend}/App/Tracking/CameraTrackerPanel.cpp
        ${_fx_frontend}/App/Tracking/CameraTrackerPanel.h
        ${_fx_frontend}/App/Tracking/CameraTrackResults.cpp
        ${_fx_frontend}/App/Tracking/CameraTrackResults.h
        ${_fx_frontend}/App/Tracking/CameraTrackingController.cpp
        ${_fx_frontend}/App/Tracking/CameraTrackingController.h
        ${_fx_frontend}/App/Tracking/PlanarTrackerPanel.cpp
        ${_fx_frontend}/App/Tracking/PlanarTrackerPanel.h
        ${_fx_frontend}/App/Tracking/PlanarTrackingController.cpp
        ${_fx_frontend}/App/Tracking/PlanarTrackingController.h
        ${_fx_frontend}/App/Tracking/TrackerOverlay.cpp
        ${_fx_frontend}/App/Tracking/TrackerOverlay.h
        ${_fx_frontend}/App/Tracking/TrackerPanel.cpp
        ${_fx_frontend}/App/Tracking/TrackerPanel.h
        ${_fx_frontend}/App/Tracking/TrackerResults.cpp
        ${_fx_frontend}/App/Tracking/TrackerResults.h
        ${_fx_frontend}/App/Tracking/TrackingController.cpp
        ${_fx_frontend}/App/Tracking/TrackingController.h
        ${_fx_frontend}/App/Audio/AudioLevelMeter.cpp
        ${_fx_frontend}/App/Audio/AudioMixerPanel.cpp
        ${_fx_frontend}/App/Audio/OutputRoutingDialog.cpp
        ${_fx_frontend}/App/Audio/OutputRoutingDialog.h
        ${_fx_frontend}/App/Audio/EqCurveView.cpp
        ${_fx_frontend}/App/Audio/ProcessingPanel.cpp
        ${_fx_frontend}/App/Audio/RecordController.cpp
        ${_fx_frontend}/App/Audio/SoundBrowser.cpp
        ${_fx_frontend}/App/Audio/SpatialPanel.cpp
        ${_fx_frontend}/App/Audio/SpatialViewport.cpp
        ${_fx_frontend}/App/Audio/SpeakerLevelBar.cpp
        ${_fx_frontend}/App/Audio/SpeakerLevelBar.h
        ${_fx_frontend}/App/Audio/SpeakerList.cpp
        ${_fx_frontend}/App/Audio/SpeakerList.h
        ${_fx_frontend}/App/Audio/SpeakerStates.h
        ${_fx_frontend}/App/Color/ColorPanel.cpp
        ${_fx_frontend}/App/Color/GradeTools.cpp
        ${_fx_frontend}/App/Color/GradeTools.h
        # The stages of a grade and the tools of one, a page each
        ${_fx_frontend}/App/Color/Curves/CurveEditor.cpp
        ${_fx_frontend}/App/Color/Curves/CurveEditor.h
        ${_fx_frontend}/App/Color/Curves/CurvesPage.cpp
        ${_fx_frontend}/App/Color/Curves/CurvesPage.h
        ${_fx_frontend}/App/Color/Pages/LutPage.cpp
        ${_fx_frontend}/App/Color/Pages/LutPage.h
        ${_fx_frontend}/App/Color/Pages/PrimariesPage.cpp
        ${_fx_frontend}/App/Color/Pages/PrimariesPage.h
        ${_fx_frontend}/App/Color/Pages/QualifierPage.cpp
        ${_fx_frontend}/App/Color/Pages/QualifierPage.h
        ${_fx_frontend}/App/Color/Pages/StagePage.cpp
        ${_fx_frontend}/App/Color/Pages/StagePage.h
        ${_fx_frontend}/App/Color/Stages/GradeKeyRow.cpp
        ${_fx_frontend}/App/Color/Stages/GradeKeyRow.h
        ${_fx_frontend}/App/Color/Stages/StageStrip.cpp
        ${_fx_frontend}/App/Color/Stages/StageStrip.h
        ${_fx_frontend}/App/Color/Window/WindowEditor.cpp
        ${_fx_frontend}/App/Color/Window/WindowEditor.h
        ${_fx_frontend}/App/Color/Window/WindowPage.cpp
        ${_fx_frontend}/App/Color/Window/WindowPage.h
        # Color page controls: value row, tone wheel column, wheel, slider, value
        # field, before/after comparison
        ${_fx_frontend}/App/Color/Controls/ColorWheel.cpp
        ${_fx_frontend}/App/Color/Controls/CompareControl.cpp
        ${_fx_frontend}/App/Color/Controls/DragSpinBox.cpp
        ${_fx_frontend}/App/Color/Controls/FineDrag.h
        ${_fx_frontend}/App/Color/Controls/FineSlider.cpp
        ${_fx_frontend}/App/Color/Controls/GradeValueRow.cpp
        ${_fx_frontend}/App/Color/Controls/ToneBalance.h
        ${_fx_frontend}/App/Color/Controls/ToneWheelColumn.cpp
        # Color page looks (copy / paste, saved looks) and the scopes dock
        ${_fx_frontend}/App/Color/Looks/LookMenu.cpp
        ${_fx_frontend}/App/Color/Scopes/ScopeView.cpp
        ${_fx_frontend}/App/Captions/CaptionPanel.cpp
        ${_fx_frontend}/App/Captions/CaptionPanel.h
        ${_fx_frontend}/App/Export/ExportCheck.cpp
        ${_fx_frontend}/App/Export/ExportCheck.h
        ${_fx_frontend}/App/Welcome/CinemaMode.cpp
        ${_fx_frontend}/App/Welcome/CinemaMode.h
        ${_fx_frontend}/App/Welcome/StudioDemo.cpp
        ${_fx_frontend}/App/Welcome/StudioDemo.h
        ${_fx_frontend}/App/Welcome/WelcomeDialog.cpp
        ${_fx_frontend}/App/Welcome/WelcomeDialog.h
        ${_fx_frontend}/App/About/AboutDialog.cpp
        ${_fx_frontend}/App/About/AboutDialog.h
        ${_fx_frontend}/App/Export/ExportCheckDialog.cpp
        ${_fx_frontend}/App/Export/ExportCheckDialog.h
        ${_fx_frontend}/App/Export/LoudnessCombo.h
        ${_fx_frontend}/App/Color/Scopes/ScopesPanel.cpp
        ${_fx_frontend}/App/Effects/EffectParameterEditor.cpp
        ${_fx_frontend}/App/Effects/EffectsPanel.cpp
        ${_fx_frontend}/App/Effects/EffectNodeGraph.cpp
        ${_fx_frontend}/App/Effects/EffectNodeLayout.cpp
        ${_fx_frontend}/App/Effects/NodeLibraryPanel.cpp
        ${_fx_frontend}/App/Effects/NodeSearchPopup.cpp
        ${_fx_frontend}/App/Effects/NodeUsage.cpp
        ${_fx_frontend}/App/Effects/NodeViewerPanel.cpp
        ${_fx_frontend}/App/Effects/ClipTargetSelector.cpp
        ${_fx_frontend}/App/Effects/TimelineEffectsLibrary.cpp
        ${_fx_frontend}/App/Inspector/ClipInspector.cpp
        ${_fx_frontend}/App/Inspector/ClipInspector.h
        ${_fx_frontend}/App/Inspector/EdgeEffectPanel.cpp
        ${_fx_frontend}/App/Export/AudioExportDialog.cpp
        ${_fx_frontend}/App/Export/TimelineAudioMix.cpp
        ${_fx_frontend}/App/Export/VideoExportOptionsDialog.cpp
        ${_fx_frontend}/App/Export/VideoExportDialog.cpp
        ${_fx_frontend}/App/Export/TimelineFrameProducer.cpp
        ${_fx_frontend}/App/Export/TimelineLayers.cpp
        ${_fx_frontend}/App/Export/TimelineLayers.h
        ${_fx_frontend}/App/MainWindowConform.cpp
        ${_fx_frontend}/App/MainWindowSurfaces.cpp
        ${_fx_frontend}/App/MainWindowPlugins.cpp
        ${_fx_frontend}/App/Effects/OfxPluginsDialog.cpp
        ${_fx_frontend}/App/Effects/OfxPluginsDialog.h
        ${_fx_frontend}/App/MainWindowDriver.cpp
        ${_fx_frontend}/App/MainWindowVideoOutput.cpp
        ${_fx_frontend}/App/ControlSurfaces/ControlSurfaceDialog.cpp
        ${_fx_frontend}/App/ControlSurfaces/ControlSurfaceDialog.h
        ${_fx_frontend}/App/ControlSurfaces/ControlSurfaces.cpp
        ${_fx_frontend}/App/ControlSurfaces/ControlSurfaces.h
        ${_fx_frontend}/App/ControlSurfaces/SurfaceActions.cpp
        ${_fx_frontend}/App/ControlSurfaces/SurfaceActions.h
        ${_fx_frontend}/App/MainWindowMulticam.cpp
        ${_fx_frontend}/App/Multicam/MulticamDialog.cpp
        ${_fx_frontend}/App/Multicam/MulticamGroup.cpp
        ${_fx_frontend}/App/Multicam/MulticamPanel.cpp
        ${_fx_frontend}/App/Multicam/MulticamSync.cpp
        ${_fx_frontend}/App/Timeline/TimelineWidgetMulticam.cpp
        ${_fx_frontend}/App/Media/MediaSearch.cpp
        ${_fx_frontend}/App/Media/RelinkDialog.cpp
        ${_fx_frontend}/App/MainWindowProject.cpp
        ${_fx_frontend}/App/About/CrashReportsDialog.cpp
        ${_fx_frontend}/App/Project/Autosave.cpp
        ${_fx_frontend}/App/Project/AutosaveStore.cpp
        ${_fx_frontend}/App/Settings/SavingSettingsPage.cpp
        ${_fx_frontend}/App/Project/ProjectDocument.cpp
        ${_fx_frontend}/App/Project/ProjectSnapshot.cpp
        ${_fx_frontend}/App/Project/TimelineBook.cpp
        ${_fx_frontend}/App/Project/TimelineTabs.cpp
        ${_fx_frontend}/App/Settings/MemorySettings.cpp
        ${_fx_frontend}/App/Settings/MemorySettings.h
        ${_fx_frontend}/App/Settings/MemorySettingsPage.cpp
        ${_fx_frontend}/App/Settings/MemorySettingsPage.h
        ${_fx_frontend}/App/Settings/Scene3DSettings.cpp
        ${_fx_frontend}/App/Settings/Scene3DSettings.h
        ${_fx_frontend}/App/Settings/Scene3DSettingsPage.cpp
        ${_fx_frontend}/App/Settings/Scene3DSettingsPage.h
        ${_fx_frontend}/App/Settings/SettingsDialog.cpp
        ${_fx_frontend}/App/Settings/SettingsDialog.h
        ${_fx_frontend}/App/Settings/ShortcutSettingsPage.cpp
        ${_fx_frontend}/App/Settings/ShortcutSettingsPage.h
        ${_fx_frontend}/App/Settings/TimelineSettings.cpp
        ${_fx_frontend}/App/Settings/TimelineSettings.h
        ${_fx_frontend}/App/Shortcuts/ShortcutManager.cpp
        ${_fx_frontend}/App/Theme/AppTheme.cpp
        ${_fx_frontend}/App/Theme/MatchDelegate.cpp
        ${_fx_frontend}/App/Theme/MatchDelegate.h
        ${_fx_frontend}/App/Theme/FontFamilies.h
        ${_fx_frontend}/App/Timeline/PlaybackClock.h
        ${_fx_frontend}/App/Timeline/MarkerDialog.cpp
        ${_fx_frontend}/App/Timeline/MarkerDialog.h
        ${_fx_frontend}/App/Timeline/LiveLanes.cpp
        ${_fx_frontend}/App/Timeline/TimelineWidget.cpp
        ${_fx_frontend}/App/Timeline/TimelineWidgetClips.cpp
        ${_fx_frontend}/App/Timeline/Tools/CutTool.cpp
        ${_fx_frontend}/App/SourceMonitor/SourceMonitor.cpp
        ${_fx_frontend}/App/SourceMonitor/SourceMonitor.h
        ${_fx_frontend}/App/SourceMonitor/SourceRuler.cpp
        ${_fx_frontend}/App/SourceMonitor/SourceRuler.h
        ${_fx_frontend}/App/Transport/TimelineAudioClock.h
        ${_fx_frontend}/App/Transport/TransportControl.cpp
        ${_fx_frontend}/App/Transport/TransportControl.h
        ${_fx_frontend}/App/Viewer/ImageViewer.cpp
        ${_fx_frontend}/App/Effects/CurvePlot.cpp
        ${_fx_frontend}/App/Effects/FrameAxis.h
        ${_fx_frontend}/App/Effects/KeyframeStrip.cpp
        ${_fx_frontend}/App/Effects/KeyframeCurveEditor.cpp
        ${_fx_frontend}/App/Effects/KeyframeCurvePanel.cpp
        ${_fx_frontend}/App/Effects/FocusPicker.cpp
        ${_fx_frontend}/App/Effects/FocusPicker.h
        ${_fx_frontend}/App/Effects/Roto/RotoEditor.cpp
        ${_fx_frontend}/App/Effects/Roto/RotoEditor.h
        ${_fx_frontend}/App/Effects/Roto/RotoPanel.cpp
        ${_fx_frontend}/App/Effects/Roto/RotoPanel.h
        ${_fx_frontend}/App/Effects/Roto/ShapeProperties.cpp
        ${_fx_frontend}/App/Effects/Roto/ShapeProperties.h
        ${_fx_frontend}/App/Effects/Roto/StrokeProperties.cpp
        ${_fx_frontend}/App/Effects/Roto/StrokeProperties.h
        # Shuffle and Channel Copy: layers and matrix; the tools of a Grid Warp.
        ${_fx_frontend}/App/Effects/ChannelPanel.cpp
        ${_fx_frontend}/App/Effects/Cryptomatte/CryptomattePanel.cpp
        ${_fx_frontend}/App/Effects/Cryptomatte/CryptomattePanel.h
        ${_fx_frontend}/App/Effects/Cryptomatte/ObjectPicker.cpp
        ${_fx_frontend}/App/Effects/Cryptomatte/ObjectPicker.h
        ${_fx_frontend}/App/Effects/RoutingMatrix.cpp
        ${_fx_frontend}/App/Effects/WarpGridPanel.cpp
        ${_fx_frontend}/App/Effects/ParameterLinkDialog.cpp
        ${_fx_frontend}/App/Viewer/BezierOverlay.cpp
        ${_fx_frontend}/App/Viewer/FrameGrabber.cpp
        ${_fx_frontend}/App/Viewer/FrameGrabber.h
        ${_fx_frontend}/App/Viewer/PickOverlay.cpp
        ${_fx_frontend}/App/Viewer/PickOverlay.h
        ${_fx_frontend}/App/Viewer/PaintOverlay.cpp
        ${_fx_frontend}/App/Viewer/PaintOverlay.h
        ${_fx_frontend}/App/Viewer/ViewerTools.cpp
        ${_fx_frontend}/App/Viewer/ViewerTools.h
        ${_fx_frontend}/App/Viewer/CornersOverlay.cpp
        ${_fx_frontend}/App/Viewer/WarpGridOverlay.cpp
        ${_fx_frontend}/App/Effects/CompositionWindow.cpp
        ${_fx_frontend}/App/Viewer/MaskOverlay.cpp
        ${_fx_frontend}/App/Media/MediaFacts.h
        ${_fx_frontend}/App/Media/ProxyMedia.cpp
        ${_fx_frontend}/App/Media/ProxyMedia.h
        ${_fx_frontend}/App/Media/SequenceDialog.cpp
        ${_fx_frontend}/App/Media/SequenceDialog.h
        ${_fx_frontend}/App/Conform/ConformDialog.cpp
        ${_fx_frontend}/App/VideoOutput/VideoOutputDialog.cpp
        ${_fx_frontend}/App/VideoOutput/VideoOutputDialog.h
        ${_fx_frontend}/App/Conform/ConformDialog.h
        ${_fx_frontend}/App/Conform/TimelineExchange.cpp
        ${_fx_frontend}/App/Conform/TimelineExchange.h
        ${_fx_frontend}/App/Export/VideoExport.cpp
        ${_fx_frontend}/App/Export/VideoExport.h
        ${_fx_frontend}/App/MainWindowScripting.cpp
        ${_fx_frontend}/App/Scripting/GraphScript.cpp
        ${_fx_frontend}/App/Scripting/GraphScript.h
        ${_fx_frontend}/App/Scripting/RenderJobs.cpp
        ${_fx_frontend}/App/Scripting/RenderJobs.h
        ${_fx_frontend}/App/Scripting/ScriptArguments.h
        ${_fx_frontend}/App/Scripting/ScriptConsole.cpp
        ${_fx_frontend}/App/Scripting/ScriptConsole.h
        ${_fx_frontend}/App/Scripting/ScriptRunner.cpp
        ${_fx_frontend}/App/Scripting/ScriptRunner.h
        ${_fx_frontend}/App/Scripting/TimelineScript.cpp
        ${_fx_frontend}/App/Scripting/TimelineScript.h
        ${_fx_frontend}/App/Viewer/FrameHold.h
        ${_fx_frontend}/App/Viewer/LayerPrefetch.cpp
        ${_fx_frontend}/App/Viewer/LayerPrefetch.h
        ${_fx_frontend}/App/Viewer/MediaFrameSources.cpp
        ${_fx_frontend}/App/Viewer/FieldBrush.cpp
        ${_fx_frontend}/App/Viewer/FieldBrush.h
        ${_fx_frontend}/App/Viewer/SceneViewport.cpp
        ${_fx_frontend}/App/Viewer/ViewportModeBar.cpp
        ${_fx_frontend}/App/Viewer/PartnerFrameSource.cpp
        ${_fx_frontend}/App/Viewer/TrimPictures.cpp
        ${_fx_frontend}/App/Viewer/TrimPictures.h
        ${_fx_frontend}/App/Viewer/VideoPreview.cpp
        ${_fx_frontend}/App/Viewer/VideoPreview.h
        ${_fx_frontend}/App/Workspace/PageBar.cpp
        ${_fx_frontend}/App/Workspace/PopoutTabs.cpp
        ${_fx_frontend}/App/Workspace/ScrollPanel.cpp
        ${_fx_frontend}/App/Workspace/SideRail.cpp
        ${_fx_frontend}/App/Workspace/LeftPanel.cpp
        ${_fx_frontend}/App/Workspace/WorkspaceArea.cpp
        ${_fx_frontend}/App/Workspace/WorkspacePage.cpp)

unset(_fx_backend)
unset(_fx_frontend)
