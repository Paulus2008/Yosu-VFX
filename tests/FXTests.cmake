# Test targets. Included from the top-level CMakeLists.txt (same scope), so
# paths are relative to the repository root and the executables land next to
# YosuVFX.exe. Sources come from the groups in cmake/FXSources.cmake.
#
#   tests/Audio     audio_mixer_tests, audio_import_tests, audio_stream_tests,
#                   spatial_audio_tests, surround_live_anim_tests, shuttle_audio_tests, audio_page_tests,
#                   audio_master_tests, source_monitor_audio_tests;
#                   Pro: audio_dsp_pro_tests
#   tests/Color     broadcast_color_tests (parts: grading, panel, signal, captions, delivery),
#                   hdr_grade_keys_tests (parts: keys, mapping, viewer, video outputs, control surfaces)
#   tests/Concurrency  stage_queue_tests
#   tests/Conform   conform_exchange_tests
#   tests/Diagnostics  crash_reporter_tests
#   tests/Edit      cinema_templates_tests, edit_templates_transitions_tests
#   tests/Effects   composition_plan_tests, transition_tests, effect_animation_tests, effect_catalog_tests, keying_tests,
#                   node_search_tests, node_tools_tests, node_tools_ui_tests, warp_distort_tests,
#                   zdefocus_tests, lensflare_morph_tests, vfx_container_bake_tests, rotopaint_tests, mask_offset_tests, optical_flow_tests
#   tests/Export    adm_conformance_tests, audio_export_tests, export_format_tests, export_pipeline_tests,
#                   export_render_path_tests,
#                   vulkan_export_tests, vulkan_keying_tests, vulkan_layer_tests, vulkan_node_tests, vulkan_tile_tests
#   tests/Extensions  ofx_cryptomatte_python_tests (parts: cryptomatte, openfx, python)
#   tests/FrameAnalysis  frame_analysis_tests
#   tests/Deep      deep_compositing_tests
#   tests/Image     exr_aov_tests
#   tests/Matting   matting_tests
#   tests/Memory    memory_tier_tests
#   tests/Inspector inspector_and_titles_tests
#   tests/Media     media_search_tests
#   tests/Multicam  multicam_tests
#   tests/Playback  layer_playback_tests
#   tests/Project   autosave_tests, project_document_tests, project_timelines_tests, studio_demo_tests
#   tests/Proxy     proxy_tests
#   tests/Scene3D   scene3d_tests, scene3d_pbr_tests, scene3d_material_tests, text3d_tests,
#                    vulkan_scene_tests, pathtracing_render_tests
#   tests/Simulation simulation_solver_tests, particle_engine_tests,
#                    particle_tier3_stress_tests, simulation_render_tests,
#                    simulation_graph_tests, simulation_bake_tests, volume_shadow_deep_tests,
#                    sparse_volume_upres_tests, multiscatter_twoway_coupling_tests,
#                    particle_volume_coupling_tests, sim_cache_invalidation_tests,
#                    rbd_physics_tests, rbd_graph_tests, liquid_solver_tests,
#                    liquid_surface_tests, liquid_graph_tests, xpbd_granular_ocean_tests
#   tests/Settings  aspect_overscan_tests, settings_and_smoothness_tests
#   tests/Text      vulkan_text_tests
#   tests/Time      rational_time_tests
#   tests/Timeline  clip_selection_tests, dynamic_tracks_tests, edit_polish_tests, edit_tools_tests, timeline_edit_tests, timeline_history_tests,
#                   timeline_model_tests, timeline_snap_tests, timeline_widget_tests,
#                   transport_tests
#   tests/Tracking  camera_tracking_tests, object_tracking_tests,
#                   planar_tracker_tests, tracking_tests
#   tests/Ui        about_dialog_tests, ui_layout_integrity_tests
#   tests/Viewer    adaptive_resolution_tests, playback_8k_bench, video_decoder_tests,
#                   vulkan_viewer_tests
#   tests/Support   shared test helpers (media fixtures with known signals, an
#                   audio device in memory)

find_package(Qt6 6.12.0 EXACT REQUIRED COMPONENTS Test)

set(FX_TEST_SUPPORT_SOURCES
        tests/Support/MediaFixtures.cpp
        tests/Support/MediaFixtures.h
        tests/Support/TestCheck.h)

# A test without YosuVFXCore: only the listed module sources.
#   fx_add_unit_test(<name> SOURCES ... [LIBRARIES ...] [FFMPEG] [VULKAN] [OCIO])
# FFMPEG adds the FFmpeg headers/libraries and copies the runtime DLLs,
# VULKAN the shaders, OCIO OpenColorIO.
function(fx_add_unit_test name)
    cmake_parse_arguments(PARSE_ARGV 1 ARG "FFMPEG;VULKAN;OCIO" "" "SOURCES;LIBRARIES")
    add_executable(${name} ${ARG_SOURCES})
    target_include_directories(${name} PRIVATE
            "${CMAKE_CURRENT_SOURCE_DIR}/src"
            "${CMAKE_CURRENT_SOURCE_DIR}/src/frontend"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests")
    target_link_libraries(${name} PRIVATE ${ARG_LIBRARIES})
    target_compile_features(${name} PRIVATE cxx_std_17)
    # The tests check with assert(): keep it in release builds.
    if(MSVC)
        target_compile_options(${name} PRIVATE /UNDEBUG)
    else()
        target_compile_options(${name} PRIVATE -UNDEBUG)
    endif()
    if(ARG_FFMPEG)
        target_include_directories(${name} PRIVATE ${FFMPEG_INCLUDE_DIRS})
        target_link_directories(${name} PRIVATE ${FFMPEG_LIBRARY_DIRS})
        target_link_libraries(${name} PRIVATE ${FFMPEG_LIBRARIES})
        if(WIN32 AND _fx_vcpkg_runtime_dlls)
            add_custom_command(TARGET ${name} POST_BUILD
                    COMMAND ${CMAKE_COMMAND} -E copy_if_different
                            ${_fx_vcpkg_runtime_dlls} $<TARGET_FILE_DIR:${name}>)
        endif()
    endif()
    if(ARG_VULKAN)
        target_link_libraries(${name} PRIVATE Vulkan::Vulkan ${FX_GLSLANG_LIBRARIES} $<$<BOOL:${WIN32}>:dxgi>)
        add_dependencies(${name} FXProgramFiles)
    endif()
    if(ARG_OCIO)
        target_link_libraries(${name} PRIVATE ${FX_OCIO_TARGET})
        target_compile_definitions(${name} PRIVATE FX_WITH_OCIO=1)
    endif()
    add_test(NAME ${name} COMMAND ${name})
    set_tests_properties(${name} PROPERTIES
            ENVIRONMENT "QT_PLUGIN_PATH=${Qt6_DIR}/../../../plugins")
endfunction()

# UI and export tests on YosuVFXCore: shaders and runtime DLLs beside the
# executable, like the application. platform: "offscreen" or "" (native,
# with Vulkan: windows appear briefly).
function(fx_add_app_test name platform)
    add_executable(${name} ${ARGN}
            resources/conform.qrc
            resources/scripting.qrc
            resources/branding.qrc
            resources/export_shaders.qrc)
    target_include_directories(${name} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/tests")
    target_link_libraries(${name} PRIVATE YosuVFXCore Qt6::Test)
    add_dependencies(${name} FXProgramFiles)
    if(WIN32 AND _fx_vcpkg_runtime_dlls)
        add_custom_command(TARGET ${name} POST_BUILD
                COMMAND "${CMAKE_COMMAND}" -E copy_if_different
                        ${_fx_vcpkg_runtime_dlls} "$<TARGET_FILE_DIR:${name}>"
                COMMAND_EXPAND_LISTS
                VERBATIM)
    endif()
    add_test(NAME ${name} COMMAND ${name})
    set(_environment "QT_PLUGIN_PATH=${Qt6_DIR}/../../../plugins")
    if(platform)
        list(APPEND _environment "QT_QPA_PLATFORM=${platform}"
                "QT_QPA_PLATFORM_PLUGIN_PATH=${Qt6_DIR}/../../../plugins/platforms")
    endif()
    set_tests_properties(${name} PROPERTIES ENVIRONMENT "${_environment}")
endfunction()

# --- Metal ----------------------------------------------------------------------
# Every shader translates to the Metal language, as MoltenVK does it on a Mac.
find_program(FX_SPIRV_CROSS_EXECUTABLE NAMES spirv-cross HINTS "$ENV{VULKAN_SDK}/Bin" "$ENV{VULKAN_SDK}/bin")
add_test(NAME neutral_paths_tests COMMAND "${CMAKE_COMMAND}" "-DTOOL=$<TARGET_FILE:neutral_paths>" "-DWORK=${CMAKE_CURRENT_BINARY_DIR}/neutral-paths"
        -P "${CMAKE_CURRENT_SOURCE_DIR}/tests/Production/neutral_paths.cmake")
if(FX_SPIRV_CROSS_EXECUTABLE)
    set(_fx_xcrun "")
    if(APPLE)
        set(_fx_xcrun "-DXCRUN=/usr/bin/xcrun")
    endif()
    add_test(NAME metal_shader_tests COMMAND "${CMAKE_COMMAND}" "-DSPIRV_CROSS=${FX_SPIRV_CROSS_EXECUTABLE}"
            "-DSHADERS=${CMAKE_CURRENT_BINARY_DIR}/resources/shaders" "-DOUTPUT=${CMAKE_CURRENT_BINARY_DIR}/generated-metal"
            ${_fx_xcrun} -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/CheckMetal.cmake")
endif()

# --- Threads --------------------------------------------------------------------
# Lock-free ring and index pool between threads: order, bounds, abort, cost.
fx_add_unit_test(stage_queue_tests
        SOURCES tests/Concurrency/stage_queue_tests.cpp ${FX_CONCURRENCY_SOURCES}
        LIBRARIES Qt6::Core)

# Scratch file, tier manager: contents after spilling and loading, budget,
# many threads, wait-free readers, speed of the drive.
fx_add_unit_test(memory_tier_tests
        SOURCES tests/Memory/memory_tier_tests.cpp ${FX_MEMORY_SOURCES}
        LIBRARIES Qt6::Core ${FX_MEMORY_LIBRARIES}
        FFMPEG)

# --- Time and timeline model --------------------------------------------------
fx_add_unit_test(timeline_model_tests
        SOURCES tests/Timeline/timeline_model_tests.cpp
                ${FX_TIMELINE_MODEL_SOURCES} ${FX_EFFECTS_SOURCES}
                ${FX_AUDIO_MIX_SOURCES} ${FX_TIME_SOURCES}
        LIBRARIES Qt6::Gui)
# Insert, overwrite, replace; ripple, roll, slip, slide; random edits against
# the rules of the timeline, and their cost with many clips.
fx_add_unit_test(timeline_edit_tests
        SOURCES tests/Timeline/timeline_edit_tests.cpp
                ${FX_TIMELINE_MODEL_SOURCES} ${FX_EFFECTS_SOURCES}
                ${FX_AUDIO_MIX_SOURCES} ${FX_TIME_SOURCES}
        LIBRARIES Qt6::Gui)
# Undo and redo: every edit and random runs of them back and forth exactly,
# with markers and audio keys; steps, limits, cost and memory with many clips.
fx_add_unit_test(timeline_history_tests
        SOURCES tests/Timeline/timeline_history_tests.cpp
                ${FX_TIMELINE_HISTORY_SOURCES} ${FX_TIMELINE_MODEL_SOURCES}
                ${FX_EFFECTS_SOURCES} ${FX_AUDIO_MIX_SOURCES} ${FX_TIME_SOURCES}
        LIBRARIES Qt6::Gui)
# Snapping: targets, reach at every zoom, what moves is no target, cost.
fx_add_unit_test(timeline_snap_tests
        SOURCES tests/Timeline/timeline_snap_tests.cpp
                ${FX_TIMELINE_MODEL_SOURCES} ${FX_EFFECTS_SOURCES}
                ${FX_AUDIO_MIX_SOURCES} ${FX_TIME_SOURCES}
        LIBRARIES Qt6::Gui)
fx_add_unit_test(rational_time_tests
        SOURCES tests/Time/rational_time_tests.cpp
                ${FX_TIMELINE_MODEL_SOURCES} ${FX_EFFECTS_SOURCES}
                ${FX_AUDIO_MIX_SOURCES} ${FX_TIME_SOURCES}
        LIBRARIES Qt6::Gui)

# --- Effects ------------------------------------------------------------------
# Effect library, stack, transitions, CPU reference kernels, audio mix and
# their project form. No GPU.
fx_add_unit_test(effect_catalog_tests
        SOURCES tests/Effects/effect_catalog_tests.cpp
                ${FX_EFFECTS_SOURCES} ${FX_AUDIO_MIX_SOURCES}
                ${FX_PROJECT_PROCESSING_SOURCES} ${FX_TIMELINE_MODEL_SOURCES}
                ${FX_TIME_SOURCES}
        LIBRARIES Qt6::Gui)
# Transitions: clips and tracks that meet, shapes (angle, softness, border,
# motion blur) on the CPU reference. No GPU.
fx_add_unit_test(transition_tests
        SOURCES tests/Effects/transition_tests.cpp
                ${FX_EFFECTS_SOURCES} ${FX_AUDIO_MIX_SOURCES}
                ${FX_PROJECT_PROCESSING_SOURCES} ${FX_TIMELINE_MODEL_SOURCES}
                ${FX_TIME_SOURCES}
        LIBRARIES Qt6::Gui)
# A composition as dispatches over images: tiles, halos and image reuse by
# playing the plan; memory of 20 and 50 nodes at 8K. No GPU.
fx_add_unit_test(composition_plan_tests
        SOURCES tests/Effects/composition_plan_tests.cpp
                ${FX_EFFECTS_SOURCES} ${FX_AUDIO_MIX_SOURCES} ${FX_TIME_SOURCES}
        LIBRARIES Qt6::Gui)
# Keyframes, media nodes (CPU reference), viewer geometry and the mask
# handles of the viewer. No GPU.
fx_add_unit_test(effect_animation_tests
        SOURCES tests/Effects/effect_animation_tests.cpp
                src/frontend/App/Viewer/MaskOverlay.cpp
                src/backend/ImageRendering/ViewerTransform.cpp
                ${FX_EFFECTS_SOURCES} ${FX_AUDIO_MIX_SOURCES}
                ${FX_PROJECT_PROCESSING_SOURCES} ${FX_TIMELINE_MODEL_SOURCES}
                ${FX_TIME_SOURCES}
        LIBRARIES Qt6::Gui)

# Node tools: expressions, links, Bézier keys and shapes, masks, merge,
# glow, canvas, names of the edits. No GPU.
fx_add_unit_test(node_tools_tests
        SOURCES tests/Effects/node_tools_tests.cpp
                ${FX_EFFECTS_SOURCES} ${FX_TIME_SOURCES}
        LIBRARIES Qt6::Gui)

# Keying: clean plate, image-based key, unmixing, guided matte, despill,
# additive key, matte inputs and the alpha state, against a screen shot whose
# alpha, foreground and screen are known exactly. No GPU.
fx_add_unit_test(keying_tests
        SOURCES tests/Effects/keying_tests.cpp
                ${FX_EFFECTS_SOURCES} ${FX_TIME_SOURCES}
        LIBRARIES Qt6::Gui)

# --- Matting ------------------------------------------------------------------
# AI mattes with ncnn: inputs of a network, engine, the bundled network, the
# node. The other networks are written by the test.
fx_add_app_test(matting_tests offscreen tests/Matting/matting_tests.cpp)
# Background analyses: queue, cache, prefetch, hold; footage in colour;
# temporal clean plates; mattes and plates from a file.
fx_add_app_test(frame_analysis_tests offscreen tests/FrameAnalysis/frame_analysis_tests.cpp)

# --- Diagnostics --------------------------------------------------------------
# Crash reports: the test starts itself and crashes in seven ways.
fx_add_unit_test(crash_reporter_tests
        SOURCES tests/Diagnostics/crash_reporter_tests.cpp ${FX_DIAGNOSTICS_SOURCES}
        LIBRARIES Qt6::Core ${FX_DIAGNOSTICS_LIBRARIES})
fx_symbol_file(crash_reporter_tests)

# --- Project ------------------------------------------------------------------
fx_add_unit_test(project_document_tests
        SOURCES tests/Project/project_document_tests.cpp
                src/frontend/App/Project/ProjectDocument.cpp
                src/backend/Audio/Library/SoundCatalog.cpp
                src/frontend/App/Settings/TimelineSettings.cpp
                src/backend/Color/Signal/SignalLimit.cpp
                src/backend/Color/Signal/VideoSignal.cpp
                ${FX_TIME_SOURCES}
        LIBRARIES Qt6::Core)

# Several timelines in one project: format, book, window, undo of each, relinking.
fx_add_app_test(project_timelines_tests offscreen tests/Project/project_timelines_tests.cpp)
# The studio demo as a project and played in the window; the welcome.
fx_add_app_test(studio_demo_tests offscreen tests/Project/studio_demo_tests.cpp)

# Autosave: versions, a program that is killed and its recovery, several
# programs at once, the newest state wins, what it costs the interface.
fx_add_app_test(autosave_tests offscreen tests/Project/autosave_tests.cpp)

# --- Media --------------------------------------------------------------------
# Missing files found again by name, size, folder, length and timecode; the
# project whose folder moved; 2000 missing among 20 000 files.
fx_add_app_test(media_search_tests offscreen tests/Media/media_search_tests.cpp
        tests/Support/MediaFixtures.cpp tests/Support/MediaFixtures.h)

# --- Multicam -----------------------------------------------------------------
# Synchronizing by sound and timecode, groups, cutting angles frame by frame
# against a reference, the panel with nine cameras, switching while playing.
fx_add_app_test(multicam_tests offscreen tests/Multicam/multicam_tests.cpp
        tests/Support/CodedClip.cpp tests/Support/CodedClip.h
        tests/Support/MediaFixtures.cpp tests/Support/MediaFixtures.h)

# --- Audio --------------------------------------------------------------------
# Mixing, clock and device latency of the timeline mixer (device optional).
fx_add_unit_test(audio_mixer_tests
        SOURCES tests/Audio/audio_mixer_tests.cpp tests/Support/MemoryOutput.h
                ${FX_AUDIO_SOURCES} ${FX_TIME_SOURCES}
        LIBRARIES Qt6::Multimedia ${FX_SOFA_LIBRARIES} ${FX_AUDIO_PLAYBACK_LIBRARIES}
        FFMPEG)
# Audio import: every container/codec fixture through AudioFileDecoder,
# the peak cache and the timeline mixer; level, channels, length, offset.
fx_add_unit_test(audio_import_tests
        SOURCES tests/Audio/audio_import_tests.cpp
                ${FX_TEST_SUPPORT_SOURCES}
                ${FX_AUDIO_SOURCES} ${FX_TIME_SOURCES}
        LIBRARIES Qt6::Multimedia Qt6::Test ${FX_SOFA_LIBRARIES} ${FX_AUDIO_PLAYBACK_LIBRARIES}
        FFMPEG)
# Streaming layer: seekable reader against the full decode (sample-exact
# seeks), ring + worker (seek latency, real-time playback, underrun, jumps,
# end, failure, seeks from another thread while the audio thread reads).
fx_add_unit_test(audio_stream_tests
        SOURCES tests/Audio/audio_stream_tests.cpp src/backend/Audio/Record/WaveFileWriter.cpp
                ${FX_TEST_SUPPORT_SOURCES}
                ${FX_AUDIO_DECODE_SOURCES} ${FX_AUDIO_STREAM_SOURCES} ${FX_AUDIO_MIX_SOURCES}
                ${FX_TIME_SOURCES}
        LIBRARIES Qt6::Core
        FFMPEG)

# Sound at other speeds: pitch-keeping grains, shuttle worker, scrubbing, the
# mixer clock forward and backward.
fx_add_unit_test(shuttle_audio_tests
        SOURCES tests/Audio/shuttle_audio_tests.cpp
                ${FX_TEST_SUPPORT_SOURCES}
                ${FX_AUDIO_SOURCES} ${FX_TIME_SOURCES}
        LIBRARIES Qt6::Multimedia ${FX_SOFA_LIBRARIES} ${FX_AUDIO_PLAYBACK_LIBRARIES}
        FFMPEG)

# Surround engine without files or device: layouts, panner, position keys,
# mix plan, downmix, headphone rendering, no allocation while mixing, and
# what a full mix costs.
fx_add_unit_test(spatial_audio_tests
        SOURCES tests/Audio/spatial_audio_tests.cpp
                ${FX_AUDIO_MIX_SOURCES} ${FX_AUDIO_HRTF_SOURCES} ${FX_TIME_SOURCES}
            LIBRARIES Qt6::Core ${FX_SOFA_LIBRARIES})
# A measured head to read, from the package of libmysofa; it is not in the source tree.
target_compile_definitions(spatial_audio_tests PRIVATE
        FX_TEST_SOFA="${_fx_vcpkg_installed_dir}/${VCPKG_TARGET_TRIPLET}/share/libmysofa/default.sofa")
# Master stage: LFE filter, true-peak limiter against a finer measurement,
# loudness against the signals of EBU Tech 3341, no allocation, cost.
fx_add_unit_test(audio_master_tests
        SOURCES tests/Audio/audio_master_tests.cpp
                ${FX_AUDIO_SPATIAL_SOURCES} ${FX_AUDIO_MASTER_SOURCES} ${FX_TIME_SOURCES}
        LIBRARIES Qt6::Core)
# Sound of the source monitor in the real window, on a device in memory: play,
# J-K-L, scrubbing, F9/F10 into the timeline, keys in the room, mixdown, and
# which of the two players has the output.
fx_add_app_test(source_monitor_audio_tests offscreen
        tests/Audio/source_monitor_audio_tests.cpp tests/Support/MemoryOutput.h
        ${FX_TEST_SUPPORT_SOURCES})
# Audio page: mixer strips with modes and layout, the spatial viewport (drag,
# wheel, keys, projection) and the audio export dialog.
fx_add_app_test(audio_page_tests offscreen
        tests/Audio/audio_page_tests.cpp ${FX_TEST_SUPPORT_SOURCES})
# A sound that moves: levels of every speaker in playback, export and on
# headphones against its keys, and the room that follows the playhead.
fx_add_app_test(surround_live_anim_tests offscreen
        tests/Audio/surround_live_anim_tests.cpp tests/Support/MemoryOutput.h
        ${FX_TEST_SUPPORT_SOURCES})

# Recording, channel strips, direct routing, room, target loudness and the
# sound library: each processor against theory, playback against export, rings
# between threads, then the panels. Counts allocations on the audio thread.
fx_add_app_test(audio_dsp_pro_tests offscreen
        tests/Audio/Pro/audio_dsp_pro_tests.cpp tests/Audio/Pro/Suites.h
        tests/Audio/Pro/processing_tests.cpp tests/Audio/Pro/mix_tests.cpp
        tests/Audio/Pro/live_tests.cpp tests/Audio/Pro/page_tests.cpp
        ${FX_TEST_SUPPORT_SOURCES})
# The bundled sounds and music: files as the synthesis gives them, levels, loops without a
# seam, stems that add up to their mix, tempo and sections; sounds of projects that moved.
fx_add_app_test(audio_music_library_tests offscreen
        tests/Audio/audio_music_library_tests.cpp
        ${FX_AUDIO_SYNTHESIS_SOURCES}
        ${FX_TEST_SUPPORT_SOURCES})
# Its search: names, German and English, typing errors, lengths, tempo, stems, order.
fx_add_app_test(sound_search_tests offscreen tests/Audio/sound_search_tests.cpp)

# --- Ui -----------------------------------------------------------------------
# Every page, node and dialog at 1280 x 720 and 2560 x 1440, with fonts of
# 100 % and 150 %: no overlaps, no clipped texts, no size deadlock.
fx_add_app_test(ui_layout_integrity_tests offscreen
        tests/Ui/ui_layout_integrity_tests.cpp
        tests/Ui/LayoutInspector.cpp tests/Ui/LayoutInspector.h
        ${FX_TEST_SUPPORT_SOURCES})
# The notices, every licence behind their links, the terms of use.
fx_add_app_test(about_dialog_tests offscreen tests/Ui/about_dialog_tests.cpp)

# --- Inspector ------------------------------------------------------------------
# Every group of the inspector (values, reset, keys, undo) and the titles (drag
# and drop, editing, project).
fx_add_app_test(inspector_and_titles_tests offscreen
        tests/Inspector/inspector_and_titles_tests.cpp
        ${FX_TEST_SUPPORT_SOURCES})
# Clips over each other: transform, crop, opacity and every blend mode.
fx_add_app_test(vulkan_layer_tests "" tests/Export/vulkan_layer_tests.cpp)
# Text: glyphs against QPainter, the GPU against the CPU reference.
fx_add_app_test(vulkan_text_tests "" tests/Text/vulkan_text_tests.cpp)

# --- Export -------------------------------------------------------------------
# Audio-only export: every codec, bit depth, rate and layout written and read
# back (channel order, level, length), headers byte for byte (WAV, RF64, BW64,
# AIFF-C, bext), ADM with objects, stems, cancel, failures.
fx_add_unit_test(audio_export_tests
        SOURCES tests/Export/audio_export_tests.cpp
                ${FX_TEST_SUPPORT_SOURCES}
                ${FX_EXPORT_ENCODE_SOURCES} ${FX_EXPORT_AUDIO_SOURCES} ${FX_MEMORY_SOURCES}
                ${FX_AUDIO_DECODE_SOURCES} ${FX_AUDIO_STREAM_SOURCES} ${FX_AUDIO_MIX_SOURCES}
                ${FX_TIME_SOURCES}
        LIBRARIES Qt6::Gui ${FX_MEMORY_LIBRARIES}
        FFMPEG)
# An ADM file with bed and objects, read by the libraries of the EBU
# (-DFX_ADM_CHECK=ON; cmake/FXAdmCheck.cmake).
if(FX_ADM_CHECK)
    include("${CMAKE_CURRENT_SOURCE_DIR}/cmake/FXAdmCheck.cmake")
    fx_add_unit_test(adm_conformance_tests
            SOURCES tests/Export/Adm/adm_conformance_tests.cpp
                    ${FX_EXPORT_ENCODE_SOURCES} ${FX_EXPORT_AUDIO_SOURCES} ${FX_MEMORY_SOURCES}
                    ${FX_AUDIO_DECODE_SOURCES} ${FX_AUDIO_STREAM_SOURCES} ${FX_AUDIO_MIX_SOURCES}
                    ${FX_TIME_SOURCES}
            LIBRARIES Qt6::Gui ${FX_MEMORY_LIBRARIES} adm FXBw64
            FFMPEG)
endif()
# Codec catalogue rules plus a real encode/probe round trip per FFmpeg codec,
# and every audio codec, container and layout with one tone per channel.
fx_add_unit_test(export_format_tests
        SOURCES tests/Export/export_format_tests.cpp ${FX_TEST_SUPPORT_SOURCES}
                ${FX_AUDIO_DECODE_SOURCES} ${FX_EXPORT_ENCODE_SOURCES} ${FX_MEMORY_SOURCES}
                ${FX_TIME_SOURCES}
        LIBRARIES Qt6::Gui ${FX_MEMORY_LIBRARIES}
        FFMPEG)
# GPU export renderer against the CPU export path (identity, OCIO pipeline
# at 16 bit, target colour space above 1, YUV 4:4:4 with alpha, letterbox,
# area filter, effect hook). Skips itself without a Vulkan device.
fx_add_unit_test(vulkan_export_tests
        SOURCES tests/Export/vulkan_export_tests.cpp
                resources/export_shaders.qrc
                ${FX_EXPORT_RENDER_SOURCES} ${FX_RENDERCORE_SOURCES}
                ${FX_EFFECTS_SOURCES} ${FX_COLOR_SOURCES} ${FX_IMAGE_RENDERING_SOURCES}
                ${FX_TIME_SOURCES} ${FX_MEMORY_SOURCES}
        LIBRARIES Qt6::Gui ${FX_MEMORY_LIBRARIES}
        VULKAN OCIO)
# Node graph kernels (glow pyramid, merge options, Bézier masks, keyers,
# pixel math, fan-out, canvas) and the VRAM mask cache, GPU against the CPU
# reference. Skips itself without a Vulkan device.
fx_add_unit_test(vulkan_node_tests
        SOURCES tests/Export/vulkan_node_tests.cpp
                resources/export_shaders.qrc
                ${FX_EXPORT_RENDER_SOURCES} ${FX_RENDERCORE_SOURCES}
                ${FX_EFFECTS_SOURCES} ${FX_COLOR_SOURCES} ${FX_IMAGE_RENDERING_SOURCES}
                ${FX_TIME_SOURCES} ${FX_MEMORY_SOURCES}
        LIBRARIES Qt6::Gui ${FX_MEMORY_LIBRARIES}
        VULKAN OCIO)
# Keying kernels and graphs on the GPU against the CPU reference, and what
# they cost at UHD. Skips itself without a Vulkan device.
fx_add_unit_test(vulkan_keying_tests
        SOURCES tests/Export/vulkan_keying_tests.cpp
                resources/export_shaders.qrc
                ${FX_EXPORT_RENDER_SOURCES} ${FX_RENDERCORE_SOURCES}
                ${FX_EFFECTS_SOURCES} ${FX_COLOR_SOURCES} ${FX_IMAGE_RENDERING_SOURCES}
                ${FX_TIME_SOURCES} ${FX_MEMORY_SOURCES}
        LIBRARIES Qt6::Gui ${FX_MEMORY_LIBRARIES}
        VULKAN OCIO)
# LensDistort and GridWarp: round trip, overscan and data window, STMap, mesh and
# its keys; the kernels on the GPU against the CPU reference (without a Vulkan
# device only the CPU part).
fx_add_unit_test(warp_distort_tests
        SOURCES tests/Effects/warp_distort_tests.cpp
                resources/export_shaders.qrc
                ${FX_EXPORT_RENDER_SOURCES} ${FX_RENDERCORE_SOURCES}
                ${FX_EFFECTS_SOURCES} ${FX_COLOR_SOURCES} ${FX_IMAGE_RENDERING_SOURCES}
                ${FX_TIME_SOURCES} ${FX_MEMORY_SOURCES}
        LIBRARIES Qt6::Gui ${FX_MEMORY_LIBRARIES}
        VULKAN OCIO)
fx_add_unit_test(rotopaint_tests
        SOURCES tests/Effects/rotopaint_tests.cpp
                resources/export_shaders.qrc
                ${FX_EXPORT_RENDER_SOURCES} ${FX_RENDERCORE_SOURCES}
                ${FX_EFFECTS_SOURCES} ${FX_COLOR_SOURCES} ${FX_IMAGE_RENDERING_SOURCES}
                ${FX_TIME_SOURCES} ${FX_MEMORY_SOURCES}
        LIBRARIES Qt6::Gui ${FX_MEMORY_LIBRARIES}
        VULKAN OCIO)
fx_add_unit_test(zdefocus_tests
        SOURCES tests/Effects/zdefocus_tests.cpp
                resources/export_shaders.qrc
                ${FX_EXPORT_RENDER_SOURCES} ${FX_RENDERCORE_SOURCES}
                ${FX_EFFECTS_SOURCES} ${FX_COLOR_SOURCES} ${FX_IMAGE_RENDERING_SOURCES}
                ${FX_TIME_SOURCES} ${FX_MEMORY_SOURCES}
        LIBRARIES Qt6::Gui ${FX_MEMORY_LIBRARIES}
        VULKAN OCIO)
# Lens flares (lights found, tracked or 3D; ghosts, rays, dust) and the morph cut on hard
# jump cuts of an interview; GPU against the CPU reference.
fx_add_app_test(lensflare_morph_tests "" tests/Effects/lensflare_morph_tests.cpp)
# Optical flow, retiming between frames and vector blur against known motion, GPU
# against the CPU reference, time at UHD.
fx_add_unit_test(optical_flow_tests
        SOURCES tests/Effects/optical_flow_tests.cpp
                resources/export_shaders.qrc
                ${FX_EXPORT_RENDER_SOURCES} ${FX_RENDERCORE_SOURCES}
                ${FX_EFFECTS_SOURCES} ${FX_COLOR_SOURCES} ${FX_IMAGE_RENDERING_SOURCES}
                ${FX_TIME_SOURCES} ${FX_MEMORY_SOURCES}
        LIBRARIES Qt6::Gui ${FX_MEMORY_LIBRARIES}
        VULKAN OCIO)

# Mask Offset: true distances against known shapes, keyers and glow with it, GPU
# against the CPU reference, time at UHD.
fx_add_unit_test(mask_offset_tests
        SOURCES tests/Effects/mask_offset_tests.cpp
                resources/export_shaders.qrc
                ${FX_EXPORT_RENDER_SOURCES} ${FX_RENDERCORE_SOURCES}
                ${FX_EFFECTS_SOURCES} ${FX_COLOR_SOURCES} ${FX_IMAGE_RENDERING_SOURCES}
                ${FX_TIME_SOURCES} ${FX_MEMORY_SOURCES}
        LIBRARIES Qt6::Gui ${FX_MEMORY_LIBRARIES}
        VULKAN OCIO)
# The same graphs in tiles and whole on the GPU: equal to the bit; 50 nodes
# at 8K within 4 GB. Skips itself without a Vulkan device.
fx_add_unit_test(vulkan_tile_tests
        SOURCES tests/Export/vulkan_tile_tests.cpp
                resources/export_shaders.qrc
                ${FX_EXPORT_RENDER_SOURCES} ${FX_RENDERCORE_SOURCES}
                ${FX_EFFECTS_SOURCES} ${FX_COLOR_SOURCES} ${FX_IMAGE_RENDERING_SOURCES}
                ${FX_TIME_SOURCES} ${FX_MEMORY_SOURCES}
        LIBRARIES Qt6::Gui ${FX_MEMORY_LIBRARIES}
        VULKAN OCIO)
# Every export codec through the real export dialog, on the GPU and the CPU
# path, decoded frame by frame; the audio of the export (mixdown, offsets,
# sources from video files); plus the runtime dependencies.
fx_add_app_test(export_render_path_tests ""
        tests/Export/export_render_path_tests.cpp ${FX_TEST_SUPPORT_SOURCES})
# The export pipeline: frame order over cuts and dissolves, throughput.
fx_add_app_test(export_pipeline_tests ""
        tests/Export/export_pipeline_tests.cpp
        tests/Support/CodedClip.cpp tests/Support/CodedClip.h)

# --- Viewer -------------------------------------------------------------------
# Shared Vulkan device: upload worker, zero-copy frames, shared viewports and
# the display LUT (readback compared with the CPU OCIO transform).
# Skips itself (exit 0) on machines without a Vulkan device.
fx_add_unit_test(vulkan_viewer_tests
        SOURCES tests/Viewer/vulkan_viewer_tests.cpp
                ${FX_RENDERCORE_SOURCES} ${FX_EFFECTS_SOURCES} ${FX_COLOR_SOURCES}
                ${FX_IMAGE_RENDERING_SOURCES} ${FX_TIME_SOURCES}
                ${FX_MEMORY_SOURCES}
        LIBRARIES Qt6::Gui ${FX_MEMORY_LIBRARIES}
        VULKAN OCIO)
# A crash of the graphics driver in the middle of the work.
fx_add_app_test(driver_crash_tests "" tests/Viewer/driver_crash_tests.cpp
        tests/Support/CodedClip.cpp tests/Support/CodedClip.h)
set_tests_properties(driver_crash_tests PROPERTIES RUN_SERIAL TRUE)
# Video decoding of viewer and export: prefetch queue, GOP cache, frame-exact
# long-GOP seeks, reverse, shuttle, hardware against software.
fx_add_app_test(video_decoder_tests "" tests/Viewer/video_decoder_tests.cpp
        tests/Support/CodedClip.cpp tests/Support/CodedClip.h)
# Alone: scrubbing has to stay below a millisecond.
set_tests_properties(video_decoder_tests PROPERTIES RUN_SERIAL TRUE)
# Auto resolution: load of several layers, pressure on the memory, hysteresis,
# pause; changes under a working decoder.
fx_add_app_test(adaptive_resolution_tests offscreen tests/Viewer/adaptive_resolution_tests.cpp
        tests/Support/CodedClip.cpp tests/Support/CodedClip.h)
# Proxies: same frames at the same times, half size, matrix, alpha; the
# background job and the switch.
fx_add_app_test(proxy_tests offscreen tests/Proxy/proxy_tests.cpp
        tests/Support/CodedClip.cpp tests/Support/CodedClip.h)

# --- Effects UI -----------------------------------------------------------------
# Bézier handles, shape panel, curve editor, links, effects canvas, undo.
fx_add_app_test(node_tools_ui_tests offscreen tests/Effects/node_tools_ui_tests.cpp)
# Node search: ranking, popup, shortcut, auto-wiring, the alpha warning.
fx_add_app_test(node_search_tests offscreen tests/Effects/node_search_tests.cpp)

# --- Timeline UI ----------------------------------------------------------------
fx_add_app_test(timeline_widget_tests offscreen tests/Timeline/timeline_widget_tests.cpp)
# 64 + 64 tracks: edits, locks, undo, the hot arrays, pairing of picture and
# sound, patch, headers, project, files with several sounds, cost.
fx_add_app_test(dynamic_tracks_tests offscreen tests/Timeline/dynamic_tracks_tests.cpp
        tests/Support/MediaFixtures.cpp tests/Support/MediaFixtures.h)
# Several clips: selecting by mouse and keys, moving, copying, pasting,
# attributes, the text form for another program; random edits against a slow
# and simple model; cost with 10 000 clips.
fx_add_app_test(clip_selection_tests offscreen tests/Timeline/clip_selection_tests.cpp)
# OTIO, FCPXML, EDL and AAF: random cuts there and back, files of other
# programs, damaged ones; finding the camera originals.
fx_add_app_test(conform_exchange_tests offscreen tests/Conform/conform_exchange_tests.cpp
        ${FX_TEST_SUPPORT_SOURCES})
# Removing transitions and fades, packing, one value for all selected clips.
fx_add_app_test(edit_polish_tests offscreen tests/Timeline/edit_polish_tests.cpp)
# A moving title over videos, looked at while it plays: no picture without the video below.
fx_add_app_test(layer_playback_tests "" tests/Playback/layer_playback_tests.cpp
        ${FX_TEST_SUPPORT_SOURCES})
# J-K-L, jog, typed timecode, scrubbing, markers, track locks and targets.
fx_add_app_test(transport_tests offscreen tests/Timeline/transport_tests.cpp)
# Source monitor (In/Out, F9/F10/F11, targets) and trim tools with their viewer.
# Transitions as pictures (ends, sizes, HDR, GPU against CPU, morph cut, cost),
# motion templates and animated titles.
fx_add_app_test(edit_templates_transitions_tests ""
        tests/Edit/edit_templates_transitions_tests.cpp tests/Edit/Suites.h
        tests/Edit/transition_look_tests.cpp tests/Edit/template_tests.cpp
        tests/Support/GpuComposition.h tests/Support/CodedClip.cpp tests/Support/CodedClip.h)

# Cinema library: looks, credits, hero shots, templates on a clip, cost in HD.
fx_add_app_test(cinema_templates_tests ""
        tests/Edit/cinema_templates_tests.cpp tests/Support/TemplateExport.h
        tests/Support/CodedClip.cpp tests/Support/CodedClip.h)

# Grading (stages, curves, windows, qualifier, tables, shot match) and broadcast
# delivery, GPU against CPU, cost at 4K.
fx_add_app_test(broadcast_color_tests ""
        tests/Color/broadcast_color_tests.cpp tests/Color/Suites.h tests/Color/grading_tests.cpp
        tests/Color/grade_panel_tests.cpp tests/Color/signal_tests.cpp
        tests/Color/caption_tests.cpp tests/Color/delivery_tests.cpp
        tests/Support/MediaFixtures.cpp tests/Support/MediaFixtures.h
        tests/Support/GpuComposition.h tests/Support/LayerPictures.h)

fx_add_app_test(edit_tools_tests offscreen tests/Timeline/edit_tools_tests.cpp
        tests/Support/CodedClip.cpp tests/Support/CodedClip.h)
target_compile_definitions(timeline_widget_tests PRIVATE
        FX_TEST_ASSETS_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/Assets")

# --- Tracking -----------------------------------------------------------------
# Global motion tracker: matrices and track model, RANSAC + Huber fit,
# synthetic pans / zooms / rotations / perspective / moving foreground,
# static and featureless pictures, scene cuts, dark frames, repeated and
# skipped frames, the cache (reuse, invalidation, cancel + resume), key
# reduction and smoothing, the Transform kernel (edges, filters,
# concatenation), motion ports, Merge match-move, results and markers in
# graph and timeline, project form, and an FFV1 file analysed at 25,
# 24000/1001 and 50 fps. No GPU.
fx_add_app_test(tracking_tests "" tests/Tracking/tracking_tests.cpp)

# Camera Tracker (3D): geometry and data package, the solver on projected
# synthetic scenes (dolly, focal and distortion solve, outliers, nodal pan,
# segments), world alignment, the feature tracker on ray-cast pictures
# (cache, cancel + resume, cuts, dark frames, mask exclusion), the graph
# (typed Track input, Follow / Offset / Baked, gaps, unchanged hash, Camera
# Manager) and Bake to Keyframes with undo. No GPU, no files.
fx_add_app_test(camera_tracking_tests "" tests/Tracking/camera_tracking_tests.cpp)

# Object Tracker (3D): boxes and flat signs with known motion (noise, outliers,
# ray-cast pictures through a mask), the alignment to an object, masks that read
# footage, the 3D Track inputs in the graph (Match Move, Stabilize, offsets, lost
# frames, other cameras) and the project form. No GPU, no files.
fx_add_app_test(object_tracking_tests "" tests/Tracking/object_tracking_tests.cpp)

# Planar Tracker and Corner Pin 2D: homographies, the surface on ray-cast
# pictures (against the reference, occluders, light, gaps, both directions),
# keys, the export to a Corner Pin, viewer handles; the pin with its mipmaps and
# shutter on the CPU and (with a Vulkan device) on the GPU against it.
fx_add_app_test(planar_tracker_tests "" tests/Tracking/planar_tracker_tests.cpp)

# --- Scene3D -----------------------------------------------------------------
# The 3D path without a GPU (math, scenes, Merge3D, import, recipe, cache) and
# the Vulkan renderer (skips without a device). OBJ fixtures: tests/Assets.
fx_add_unit_test(scene3d_tests
        SOURCES tests/Scene3D/scene3d_tests.cpp
                ${FX_SCENE3D_SOURCES} ${FX_EFFECTS_SOURCES} ${FX_TIME_SOURCES}
        LIBRARIES Qt6::Gui FXScene3DLibraries)
add_dependencies(scene3d_tests yosu_usd)
target_compile_definitions(scene3d_tests PRIVATE
        FX_TEST_ASSET_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/Assets")
fx_add_app_test(vulkan_scene_tests "" tests/Scene3D/vulkan_scene_tests.cpp)
# Materials, lights, shadows, layers (AOVs), cards, camera projection and USD
# time samples on the GPU against numbers worked out on the CPU; measures the
# time of a render.
fx_add_app_test(scene3d_pbr_tests "" tests/Scene3D/scene3d_pbr_tests.cpp)
add_dependencies(scene3d_pbr_tests yosu_usd)
target_compile_definitions(scene3d_pbr_tests PRIVATE
        FX_TEST_ASSET_DIR="${CMAKE_CURRENT_SOURCE_DIR}/tests/Assets")
# Path tracing against numbers worked out on the CPU and against the rasteriser: light,
# area lights, glass, soft shadows, bounces, catchers, motion, the denoiser, both ways to
# follow rays; that nobody waits for it; the time of a picture.
fx_add_app_test(pathtracing_render_tests "" tests/Scene3D/pathtracing_render_tests.cpp)
# Materials out of files: .mtl and UsdPreviewSurface with their pictures, on the CPU and in
# a render; which changes of which files are noticed.
fx_add_app_test(scene3d_material_tests "" tests/Scene3D/scene3d_material_tests.cpp)
add_dependencies(scene3d_material_tests yosu_usd)
# FBX: takes, materials and pictures; only where ufbx is there (FX_UFBX_ROOT).
if(FX_UFBX_ROOT AND EXISTS "${FX_UFBX_ROOT}/ufbx.c")
    fx_add_app_test(fbx_import_tests "" tests/Scene3D/fbx_import_tests.cpp)
endif()
# Text 3D: closed meshes of real fonts for every bevel, volumes, normals and uvs,
# letters on their own, the node on the GPU, the time to build it.
fx_add_app_test(text3d_tests "" tests/Scene3D/text3d_tests.cpp)
# Deep pictures: files, every step against the CPU reference and against volumes
# marched in thin slices, samples of 3D renders, deep graphs, UHD.
fx_add_app_test(deep_compositing_tests "" tests/Deep/deep_compositing_tests.cpp)
target_link_libraries(deep_compositing_tests PRIVATE OpenEXR::OpenEXR) # it writes tiles, which the program only reads
# Particles and volumes against what mechanics says: flight, drag, bounces, sources,
# divergence, buoyancy, the same bits twice; the distance field; times.
fx_add_app_test(simulation_solver_tests "" tests/Simulation/simulation_solver_tests.cpp)
# Liquids: free fall, still water, a breaking dam and its volume, obstacles and falling
# bodies, viscosity, surface tension, the narrow band, spray, the mesh, the same numbers
# as a solver of the CPU; times.
fx_add_app_test(liquid_solver_tests "" tests/Simulation/liquid_solver_tests.cpp)
# The surface of a liquid: closed, as large as what it holds, its normals and velocities,
# walls and the narrow band; times.
fx_add_app_test(liquid_surface_tests "" tests/Simulation/liquid_surface_tests.cpp)
# Particles that do not fit on the GPU: chunk by chunk the same bits, budgets of GPU and
# RAM; the force between neighbours; large files; frames read ahead.
fx_add_app_test(particle_engine_tests "" tests/Simulation/particle_engine_tests.cpp)
# 100,000,000 particles through 64 MB of the GPU and 1 GB of RAM, the rest on the drive:
# every one counted, drawn, written and read back; budgets, throughput, no stall.
fx_add_app_test(particle_tier3_stress_tests "" tests/Simulation/particle_tier3_stress_tests.cpp)
if (WIN32)
    target_link_libraries(particle_tier3_stress_tests PRIVATE psapi)
endif ()
set_tests_properties(particle_tier3_stress_tests PROPERTIES RUN_SERIAL TRUE)
# The same in pictures: every layer, between glass, shadows, deep samples; bakes bit
# by bit, damaged files, scrubbing; times.
fx_add_app_test(simulation_render_tests "" tests/Simulation/simulation_render_tests.cpp)
# Smoke among the rest: its shadow on geometry (Beer-Lambert), discs at their exact depth
# in it against a reference that cuts it at every one, several volumes, deep samples.
fx_add_app_test(multiscatter_twoway_coupling_tests "" tests/Simulation/multiscatter_twoway_coupling_tests.cpp
        tests/Simulation/two_way_bodies.cpp tests/Simulation/two_way_bodies.h)
fx_add_app_test(sparse_volume_upres_tests "" tests/Simulation/sparse_volume_upres_tests.cpp)
fx_add_app_test(volume_shadow_deep_tests "" tests/Simulation/volume_shadow_deep_tests.cpp)
# One simulation in it fills the memory of a GPU of 16 GB: nothing else beside it.
set_tests_properties(volume_shadow_deep_tests PROPERTIES RUN_SERIAL TRUE)
# Particles, volumes and geometry on each other: children, curves over a life, flow,
# feeding without gaps, obstacles, OpenVDB there and back, the nodes for it.
fx_add_app_test(particle_volume_coupling_tests "" tests/Simulation/particle_volume_coupling_tests.cpp)
# Rigid bodies: cut without a gap, fall, bounce, hang on each other and break as
# mechanics says, the same bits twice; times.
fx_add_app_test(rbd_physics_tests "" tests/Simulation/rbd_physics_tests.cpp)
# The same from the graph on: nodes, bakes, debris, pictures, motion, deep samples.
fx_add_app_test(rbd_graph_tests "" tests/Simulation/rbd_graph_tests.cpp)
# Liquids from the graph on: nodes, bodies in the water, bakes, a view that does not wait,
# pictures of both renderers.
fx_add_app_test(liquid_graph_tests "" tests/Simulation/liquid_graph_tests.cpp)
# The container in the graph: contents, outputs, wires, projects, what names a bake,
# what the compiler makes of it, 3D tracks, from the node to the pixel.
fx_add_app_test(simulation_graph_tests "" tests/Simulation/simulation_graph_tests.cpp)
# A sea of wind waves against the sum of its waves, its mesh, a liquid within it; sand and snow
# against experiments; cloth, ropes and soft bodies against statics; what they do to bodies.
fx_add_app_test(xpbd_granular_ocean_tests "" tests/Simulation/xpbd_granular_ocean_tests.cpp tests/Simulation/xpbd_granular_ocean_parts.h
        tests/Simulation/ocean_waves.cpp tests/Simulation/granular.cpp tests/Simulation/deformers.cpp)
# Expressions and what a 3D brush paints: the same on the CPU and the GPU, what they do to
# particles, smoke, liquids, sand, bodies, ropes and cloth, the brush in the view.
fx_add_app_test(simulation_field_tests "" tests/Simulation/simulation_field_tests.cpp)
# The templates that couple several systems, through the real export: beside the others.
add_test(NAME coupled_templates_tests COMMAND cinema_templates_tests coupled)
set_tests_properties(coupled_templates_tests PROPERTIES ENVIRONMENT "QT_PLUGIN_PATH=${Qt6_DIR}/../../../plugins")
# These take gigabytes of the GPU's memory: one after the other.
set_tests_properties(deep_compositing_tests simulation_solver_tests liquid_solver_tests liquid_surface_tests particle_engine_tests simulation_render_tests
        volume_shadow_deep_tests sparse_volume_upres_tests multiscatter_twoway_coupling_tests xpbd_granular_ocean_tests particle_volume_coupling_tests rbd_graph_tests liquid_graph_tests simulation_field_tests
        cinema_templates_tests coupled_templates_tests PROPERTIES RESOURCE_LOCK gpu_memory)
# As the user works with it: the view inside, bakes in the background, the badge, what
# an export finds missing.
fx_add_app_test(simulation_bake_tests "" tests/Simulation/simulation_bake_tests.cpp)
# VFX containers: grouped graphs render the same, ports from wires, the view, bakes of all
# layers and of deep samples.
fx_add_app_test(vfx_container_bake_tests "" tests/Effects/vfx_container_bake_tests.cpp)
# What makes a bake stale: files on the drive, frame rate, size, speed, numbers; that it
# is baked again by itself, once; cancelled, switched off and frozen caches.
fx_add_app_test(sim_cache_invalidation_tests "" tests/Simulation/sim_cache_invalidation_tests.cpp)
# EXR layers and sequences: names, gaps, layers alone, stills, the viewer cache
# on the scratch drive. Alone: it measures the memory an 8K export takes.
fx_add_app_test(exr_aov_tests "" tests/Image/exr_aov_tests.cpp)
set_tests_properties(exr_aov_tests PROPERTIES RUN_SERIAL TRUE)
# These judge times of a few milliseconds: other suites beside them would be measured too.
set_tests_properties(audio_stream_tests audio_mixer_tests audio_dsp_pro_tests tracking_tests broadcast_color_tests
        edit_templates_transitions_tests rbd_physics_tests PROPERTIES RUN_SERIAL TRUE)

# On request (FX_8K_CLIPS=<directory>): Auto resolution with real 8K playback
# in the main window. Natively, for the Vulkan viewer.
fx_add_app_test(playback_8k_bench "" tests/Viewer/playback_8k_bench.cpp)

# --- Settings -------------------------------------------------------------------
# Data window and display window: 3:2, 4:3, 9:16 and anamorphic files moved,
# turned and scaled on the canvas show all their pixels in viewer, export and
# CPU reference; passes, culling, pixel aspect of files, handles. Alone: it
# measures the GPU.
fx_add_app_test(aspect_overscan_tests "" tests/Settings/aspect_overscan_tests.cpp
        tests/Support/MediaFixtures.cpp tests/Support/MediaFixtures.h)
# Parameters from the slider to the pixel: pivots, viewer = export = CPU, retime
# without drift, cost of a drag, many layers, settings through save and load.
# Alone: it measures milliseconds.
fx_add_app_test(settings_and_smoothness_tests "" tests/Settings/settings_and_smoothness_tests.cpp
        tests/Support/CodedClip.cpp tests/Support/CodedClip.h)
set_tests_properties(aspect_overscan_tests settings_and_smoothness_tests PROPERTIES RUN_SERIAL TRUE)

# --- Production -----------------------------------------------------------------
# Sixteen jobs as they come in, each from the footage over its graph to the finished
# file: what is in the picture and in the sound, cost, memory, no stall of the GUI.
fx_add_app_test(production_workflows_16_tests ""
        tests/Production/production_workflows_16_tests.cpp
        tests/Production/Film.cpp tests/Production/Film.h tests/Production/Footage.cpp tests/Production/Footage.h
        tests/Production/simulation_jobs.cpp tests/Production/tracking_jobs.cpp
        tests/Production/compositing_jobs.cpp tests/Production/finishing_jobs.cpp
        ${FX_TEST_SUPPORT_SOURCES})

# They measure clocks and devices in real time: beside other suites they would measure those.
set_tests_properties(audio_mixer_tests source_monitor_audio_tests surround_live_anim_tests multicam_tests layer_playback_tests production_workflows_16_tests PROPERTIES RUN_SERIAL TRUE)

# Cryptomatte ids of a renderer's files; OpenFX plugins (read, described, rendered, one
# that crashes); Python scripts (the module, its process, projects, node graphs, exports).
fx_add_app_test(ofx_cryptomatte_python_tests "" tests/Extensions/ofx_cryptomatte_python_tests.cpp
        tests/Extensions/ExtensionSuites.h tests/Extensions/cryptomatte.cpp tests/Extensions/openfx.cpp
        tests/Extensions/python.cpp tests/Support/CodedClip.cpp tests/Support/CodedClip.h)
# Plugins as other makers build them, one of which crashes.
foreach(_plugin ofx_test_plugin ofx_crash_plugin)
    add_library(${_plugin} MODULE tests/Extensions/OfxTestPlugin.cpp)
    set_target_properties(${_plugin} PROPERTIES PREFIX "" SUFFIX ".ofx")
    target_include_directories(${_plugin} PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/src")
    add_dependencies(ofx_cryptomatte_python_tests ${_plugin})
endforeach()
target_compile_definitions(ofx_crash_plugin PRIVATE FX_TEST_CRASHES)
# Keys of every grading tool, the HDR viewer, video outputs, control surfaces.
fx_add_app_test(hdr_grade_keys_tests "" tests/Color/hdr_grade_keys_tests.cpp tests/Color/HdrSuites.h
        tests/Color/hdr_viewer.cpp tests/Color/video_outputs.cpp
        tests/Color/control_surfaces.cpp)
# Stands in for the NDI runtime.
add_library(hdr_ndi_stub SHARED tests/Color/NdiStub.cpp)
set_target_properties(hdr_ndi_stub PROPERTIES PREFIX "")
add_dependencies(hdr_grade_keys_tests hdr_ndi_stub)

# It measures the pace of video outputs to the millisecond: nothing beside it.
set_tests_properties(hdr_grade_keys_tests PROPERTIES RUN_SERIAL TRUE)
