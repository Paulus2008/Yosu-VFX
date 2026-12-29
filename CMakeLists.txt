cmake_minimum_required(VERSION 3.21)
project(YosuVFX VERSION 1.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)

find_package(Qt6 6.12.0 EXACT REQUIRED COMPONENTS Multimedia Network Widgets)
find_package(ncnn CONFIG REQUIRED)
find_package(zstd CONFIG REQUIRED) # backend/Memory
if(VCPKG_INSTALLED_DIR)
    set(_fx_vcpkg_installed_dir "${VCPKG_INSTALLED_DIR}")
else()
    set(_fx_vcpkg_installed_dir "${CMAKE_SOURCE_DIR}/vcpkg_installed")
endif()
if(VCPKG_TARGET_TRIPLET)
    set(_fx_ffmpeg_cmake_dir
            "${_fx_vcpkg_installed_dir}/${VCPKG_TARGET_TRIPLET}/share/ffmpeg")
    if(EXISTS "${_fx_ffmpeg_cmake_dir}/FindFFMPEG.cmake")
        list(PREPEND CMAKE_MODULE_PATH "${_fx_ffmpeg_cmake_dir}")
    endif()
endif()
find_package(FFMPEG MODULE REQUIRED)
if(_fx_ffmpeg_cmake_dir)
    set(FFMPEG_INCLUDE_DIRS
            "${_fx_vcpkg_installed_dir}/${VCPKG_TARGET_TRIPLET}/include")
endif()

# SOFA files with head-related responses (headphone monitoring).
# Found by file: its CMake package asks for zlib, which only the static
# library needs.
find_path(FX_SOFA_INCLUDE_DIR mysofa.h REQUIRED
        HINTS "${_fx_vcpkg_installed_dir}/${VCPKG_TARGET_TRIPLET}/include")
find_library(FX_SOFA_LIBRARY NAMES mysofa_shared mysofa REQUIRED
        HINTS "${_fx_vcpkg_installed_dir}/${VCPKG_TARGET_TRIPLET}/lib")
add_library(FXSofa INTERFACE)
target_include_directories(FXSofa INTERFACE "${FX_SOFA_INCLUDE_DIR}")
target_link_libraries(FXSofa INTERFACE "${FX_SOFA_LIBRARY}")
set(FX_SOFA_LIBRARIES FXSofa)

find_package(Vulkan REQUIRED)
# Run-time GLSL -> SPIR-V (the OpenColorIO export shader).
find_package(glslang CONFIG REQUIRED
        HINTS "${_fx_vcpkg_installed_dir}/${VCPKG_TARGET_TRIPLET}")
set(FX_GLSLANG_LIBRARIES glslang::glslang glslang::glslang-default-resource-limits glslang::SPIRV)
find_program(FX_GLSLC_EXECUTABLE
        NAMES glslc
        HINTS "${_fx_vcpkg_installed_dir}/${VCPKG_TARGET_TRIPLET}/tools/shaderc" "$ENV{VULKAN_SDK}/bin"
        REQUIRED)
set(_fx_shader_sources
        src/backend/Shaders/video_convert.comp
        src/backend/Shaders/video_export.comp
        src/backend/Shaders/export_pack.comp
        src/backend/Shaders/video_viewer.vert
        src/backend/Shaders/video_viewer.frag
        src/backend/Shaders/video_overlay.frag
        src/backend/Shaders/video_output.comp
        src/backend/Shaders/scopes.comp)
file(GLOB _fx_shader_includes CONFIGURE_DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/src/backend/Shaders/Signal/*.glsl")
set(FX_SHADER_OUTPUTS)
foreach(_fx_shader_source IN LISTS _fx_shader_sources)
    get_filename_component(_fx_shader_name "${_fx_shader_source}" NAME)
    set(_fx_shader_output "${CMAKE_CURRENT_BINARY_DIR}/generated-shaders/${_fx_shader_name}.spv")
    add_custom_command(
            OUTPUT "${_fx_shader_output}"
            COMMAND "${CMAKE_COMMAND}" -E make_directory
                    "${CMAKE_CURRENT_BINARY_DIR}/generated-shaders"
            COMMAND "${FX_GLSLC_EXECUTABLE}" --target-env=vulkan1.0 -O
                    "${CMAKE_CURRENT_SOURCE_DIR}/${_fx_shader_source}"
                    -I "${CMAKE_CURRENT_SOURCE_DIR}/src/backend/Shaders" -o "${_fx_shader_output}"
            DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/${_fx_shader_source}" ${_fx_shader_includes}
            COMMENT "Compiling Vulkan shader ${_fx_shader_name}"
            VERBATIM)
    list(APPEND FX_SHADER_OUTPUTS "${_fx_shader_output}")
endforeach()
# Precision variants of the viewer conversion shaders (timeline bit depth)
# and of the effect kernels (GPU compute effects, viewer and export).
file(GLOB _fx_shader_includes CONFIGURE_DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/src/backend/Shaders/Effects/*.glsl")
foreach(_fx_shader_base IN ITEMS video_convert working_effects)
    foreach(_fx_image_format IN ITEMS rgba16f rgba32f)
        set(_fx_highest 1e30)
        if(_fx_image_format STREQUAL rgba16f)
            set(_fx_highest 65504.0)
        endif()
        set(_fx_shader_output
                "${CMAKE_CURRENT_BINARY_DIR}/generated-shaders/${_fx_shader_base}.${_fx_image_format}.comp.spv")
        add_custom_command(
                OUTPUT "${_fx_shader_output}"
                COMMAND "${CMAKE_COMMAND}" -E make_directory
                        "${CMAKE_CURRENT_BINARY_DIR}/generated-shaders"
                COMMAND "${FX_GLSLC_EXECUTABLE}" --target-env=vulkan1.0 -O
                        "-DFX_IMAGE_FORMAT=${_fx_image_format}" "-DFX_HIGHEST=${_fx_highest}"
                        "${CMAKE_CURRENT_SOURCE_DIR}/src/backend/Shaders/${_fx_shader_base}.comp"
                        -I "${CMAKE_CURRENT_SOURCE_DIR}/src/backend/Shaders" -o "${_fx_shader_output}"
                DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/backend/Shaders/${_fx_shader_base}.comp"
                        ${_fx_shader_includes}
                COMMENT "Compiling Vulkan shader ${_fx_shader_base} (${_fx_image_format})"
                VERBATIM)
        list(APPEND FX_SHADER_OUTPUTS "${_fx_shader_output}")
    endforeach()
endforeach()
# The same step of a simulation always gives the same bits.
add_executable(exact_shader tools/exact_shader/main.cpp)
target_link_options(exact_shader PRIVATE $<$<BOOL:${MINGW}>:-static>)
# The 3D and deep renderer and the simulations: one source per kind of shader, its variants by defines
# (<source>[.<variant>].spv).
file(GLOB _fx_shader_includes CONFIGURE_DEPENDS
        "${CMAKE_CURRENT_SOURCE_DIR}/src/backend/Shaders/Scene3D/*.glsl"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/backend/Shaders/Simulation/*.glsl"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/backend/Shaders/Volumes/*.glsl"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/backend/Shaders/PathTracing/*.glsl")
foreach(_fx_scene_shader IN ITEMS
        "scene3d_mesh.vert" "scene3d_mesh.vert;shadow;-DFX_SHADOW"
        "scene3d_mesh.frag" "scene3d_mesh.frag;shadow;-DFX_SHADOW" "scene3d_mesh.frag;data;-DFX_DATA"
        "scene3d_mesh.frag;collect;-DFX_COLLECT" "scene3d_mesh.frag;collect_ms;-DFX_COLLECT;-DFX_MULTISAMPLE"
        "scene3d_mesh.frag;solid;-DFX_SOLID" "scene3d_mesh.frag;count;-DFX_COUNT" "scene3d_mesh.frag;fill;-DFX_FILL"
        "scene3d_mesh.frag;reflect;-DFX_REFLECT" "scene3d_dome.comp" "scene3d_seen.comp"
        "scene3d_seen.comp;first;-DFX_FIRST" "scene3d_seen.comp;first_ms;-DFX_FIRST;-DFX_MULTISAMPLE"
        "scene3d_line.vert" "scene3d_line.frag" "scene3d_screen.vert" "scene3d_picture.frag"
        "scene3d_smear.frag" "scene3d_smear.frag;tiles;-DFX_TILES" "scene3d_smear.frag;around;-DFX_AROUND"
    "scene3d_sort.comp" "scene3d_resolve.frag" "scene3d_resolve.frag;ms;-DFX_MULTISAMPLE"
        "scene3d_resolve.frag;volumes;-DFX_VOLUMES" "scene3d_resolve.frag;volumes_ms;-DFX_VOLUMES;-DFX_MULTISAMPLE"
        "path_trace.comp" "path_trace.comp;query;-DFX_RAY_QUERY"
        "path_trace.comp;matter;-DFX_MATTER" "path_trace.comp;matter.query;-DFX_MATTER;-DFX_RAY_QUERY" "path_sky.comp" "path_relief.comp"
        "path_filter.comp" "path_filter.comp;start;-DFX_START" "path_filter.comp;show;-DFX_SHOW"
        "path_filter.comp;show_float;-DFX_SHOW;-DFX_FLOAT"
        "deep.comp;scan;-DFX_SCAN" "deep.comp;scene;-DFX_SCENE" "deep.comp;scene_ms;-DFX_SCENE;-DFX_MULTISAMPLE"
        "deep.comp;reach;-DFX_SCENE;-DFX_REACH" "deep.comp;reach_ms;-DFX_SCENE;-DFX_REACH;-DFX_MULTISAMPLE"
        "deep.comp;picture;-DFX_PICTURE" "deep.comp;numbers;-DFX_NUMBERS"
        "deep.comp;place;-DFX_PLACE" "deep.comp;merge;-DFX_MERGE" "deep.comp;map;-DFX_MAP"
        "deep.comp;flatten;-DFX_FLATTEN"
        "particles.comp;move;-DFX_MOVE" "particles.comp;emit;-DFX_EMIT" "particles.comp;count;-DFX_COUNT"
        "particles.comp;sum;-DFX_SUM" "particles.comp;place;-DFX_PLACE" "particles.comp;gather;-DFX_GATHER"
        "particle_inject.comp;mark;-DFX_MARK" "particle_inject.comp;splat;-DFX_SPLAT" "particle_inject.comp;inject;-DFX_INJECT"
        "volume.comp;carry;-DFX_CARRY" "volume.comp;correct;-DFX_CORRECT" "volume.comp;feed;-DFX_FEED"
        "volume.comp;curl;-DFX_CURL" "volume.comp;force;-DFX_FORCE" "volume.comp;diverge;-DFX_DIVERGE"
        "volume.comp;press;-DFX_PRESS" "volume.comp;project;-DFX_PROJECT" "volume.comp;light;-DFX_LIGHT"
        "volume_bricks.comp;keep;-DFX_KEEP" "volume_bricks.comp;box;-DFX_BOX" "volume_bricks.comp;free;-DFX_FREE"
        "volume_bricks.comp;take;-DFX_TAKE" "volume_bricks.comp;count;-DFX_COUNT" "volume_bricks.comp;clear;-DFX_CLEAR" "volume_bricks.comp;see;-DFX_SEE"
        "volume_detail.comp;want;-DFX_WANT" "volume_detail.comp;drift;-DFX_DRIFT" "volume_detail.comp;sharpen;-DFX_SHARPEN"
        "volume_detail.comp;mean;-DFX_MEAN" "volume_detail.comp;match;-DFX_MATCH"
        "liquid_particles.comp;mask;-DFX_MASK" "liquid_particles.comp;drive;-DFX_DRIVE" "liquid_particles.comp;scatter;-DFX_SCATTER" "liquid_particles.comp;spread;-DFX_SPREAD" "liquid_particles.comp;gather;-DFX_GATHER"
        "liquid_particles.comp;holes;-DFX_HOLES" "liquid_particles.comp;move;-DFX_MOVE" "liquid_particles.comp;arguments;-DFX_ARGUMENTS"
        "liquid_grid.comp;emit;-DFX_EMIT" "liquid_grid.comp;weigh;-DFX_WEIGH" "liquid_grid.comp;seed;-DFX_SEED" "liquid_grid.comp;mark;-DFX_MARK"
        "liquid_grid.comp;active;-DFX_ACTIVE" "liquid_grid.comp;list;-DFX_LIST" "liquid_grid.comp;clear;-DFX_CLEAR"
        "liquid_grid.comp;solid;-DFX_SOLID" "liquid_grid.comp;carry;-DFX_CARRY" "liquid_grid.comp;combine;-DFX_COMBINE"
        "liquid_grid.comp;deepen;-DFX_DEEPEN" "liquid_grid.comp;curl;-DFX_CURL" "liquid_grid.comp;force;-DFX_FORCE"
        "liquid_grid.comp;viscous;-DFX_VISCOUS" "liquid_grid.comp;extend;-DFX_EXTEND" "liquid_grid.comp;sea;-DFX_SEA" "liquid_grid.comp;wall;-DFX_WALL"
        "liquid_grid.comp;back;-DFX_BACK" "liquid_pressure.comp;curve;-DFX_CURVE" "liquid_pressure.comp;build;-DFX_BUILD"
        "liquid_pressure.comp;coarsen;-DFX_COARSEN" "liquid_pressure.comp;start;-DFX_START" "liquid_pressure.comp;relax;-DFX_RELAX" "liquid_pressure.comp;solve;-DFX_SOLVE"
        "liquid_pressure.comp;restrict;-DFX_RESTRICT" "liquid_pressure.comp;apply;-DFX_APPLY"
        "liquid_pressure.comp;sum;-DFX_SUM" "liquid_pressure.comp;scalar;-DFX_SCALAR" "liquid_pressure.comp;advance;-DFX_ADVANCE"
        "liquid_pressure.comp;turn;-DFX_TURN" "liquid_pressure.comp;project;-DFX_PROJECT"
        "liquid_whitewater.comp;count;-DFX_COUNT" "liquid_whitewater.comp;sum;-DFX_SUM" "liquid_whitewater.comp;place;-DFX_PLACE" "liquid_whitewater.comp;drive;-DFX_DRIVE"
        "liquid_surface.comp;mark;-DFX_MARK" "liquid_surface.comp;wet;-DFX_WET" "liquid_surface.comp;active;-DFX_ACTIVE" "liquid_surface.comp;list;-DFX_LIST"
        "liquid_surface.comp;moments;-DFX_MOMENTS" "liquid_surface.comp;splat;-DFX_SPLAT" "liquid_surface.comp;field;-DFX_FIELD"
        "liquid_surface.comp;smooth;-DFX_SMOOTH" "liquid_surface.comp;shore;-DFX_SHORE" "liquid_surface.comp;border;-DFX_BORDER" "liquid_surface.comp;count;-DFX_COUNT"
        "ocean.comp;waves;-DFX_WAVES" "ocean.comp;turn;-DFX_TURN" "ocean.comp;maps;-DFX_MAPS" "ocean.comp;rougher;-DFX_ROUGHER" "ocean.comp;sheet;-DFX_SHEET"
        "liquid_surface.comp;scan;-DFX_SCAN" "liquid_surface.comp;vertices;-DFX_VERTICES" "liquid_surface.comp;triangles;-DFX_TRIANGLES"
        "particle_cull.comp;mark;-DFX_MARK" "particle_cull.comp;sum;-DFX_SUM" "particle_cull.comp;write;-DFX_WRITE"
        "particle_cull.comp;arguments;-DFX_ARGUMENTS" "particle_trace.comp" "volume_most.comp" "body_probe.comp;air;-DFX_AIR" "body_probe.comp;liquid;-DFX_LIQUID" "body_probe.comp;grains;-DFX_GRAINS" "body_probe.comp;springs;-DFX_SPRINGS"
        "grains.comp;arguments;-DFX_ARGUMENTS" "grains.comp;mark;-DFX_MARK" "grains.comp;list;-DFX_LIST" "grains.comp;solid;-DFX_SOLID" "grains.comp;clear;-DFX_CLEAR" "grains.comp;mask;-DFX_MASK"
        "grains.comp;emit;-DFX_EMIT" "grains.comp;scatter;-DFX_SCATTER" "grains.comp;grid;-DFX_GRID" "grains.comp;gather;-DFX_GATHER" "grains.comp;settle;-DFX_SETTLE" "grains.comp;publish;-DFX_PUBLISH"
        "deform.comp;load;-DFX_LOAD" "deform.comp;predict;-DFX_PREDICT" "deform.comp;stretch;-DFX_STRETCH" "deform.comp;bend;-DFX_BEND" "deform.comp;chain;-DFX_CHAIN" "deform.comp;rod;-DFX_ROD" "deform.comp;turn;-DFX_TURN" "deform.comp;solid;-DFX_SOLID"
        "deform.comp;tether;-DFX_TETHER" "deform.comp;cells;-DFX_CELLS" "deform.comp;press;-DFX_PRESS" "deform.comp;contact;-DFX_CONTACT" "deform.comp;finish;-DFX_FINISH" "deform.comp;settle;-DFX_SETTLE" "deform.comp;meet;-DFX_MEET" "deform.comp;air;-DFX_AIR"
        "particle_sort.comp;tiles;-DFX_TILES"
        "particle_sort.comp;tiles_ms;-DFX_TILES;-DFX_MULTISAMPLE" "particle_sort.comp;keys;-DFX_KEYS"
        "particle_sort.comp;count;-DFX_COUNT" "particle_sort.comp;sum;-DFX_SUM" "particle_sort.comp;scatter;-DFX_SCATTER"
        "scene3d_particle.vert" "scene3d_particle.vert;solid;-DFX_SOLID" "scene3d_particle.vert;shadow;-DFX_SOLID;-DFX_SHADOW"
        "scene3d_particle.vert;sorted;-DFX_SORTED"
        "scene3d_particle.frag" "scene3d_particle.frag;ms;-DFX_MULTISAMPLE" "scene3d_particle.frag;deep;-DFX_DEEP"
        "scene3d_particle.frag;deep_ms;-DFX_DEEP;-DFX_MULTISAMPLE"
        "scene3d_particle.frag;data;-DFX_DATA" "scene3d_particle.frag;shadow;-DFX_SHADOW" "scene3d_particle.frag;media;-DFX_MEDIA"
        "scene3d_particle.frag;media_ms;-DFX_MEDIA;-DFX_MULTISAMPLE" "scene3d_particle.frag;count;-DFX_COUNT"
        "scene3d_particle.frag;fill;-DFX_FILL"
        "scene3d_volume.comp" "scene3d_volume.frag;data;-DFX_DATA" "scene3d_volume.frag;count;-DFX_COUNT" "scene3d_volume.frag;fill;-DFX_FILL")
    set(_fx_shader_defines ${_fx_scene_shader})
    list(POP_FRONT _fx_shader_defines _fx_shader_name _fx_shader_variant)
    set(_fx_shader_output "${CMAKE_CURRENT_BINARY_DIR}/generated-shaders/${_fx_shader_name}")
    if(_fx_shader_variant)
        string(APPEND _fx_shader_output ".${_fx_shader_variant}")
    endif()
    string(APPEND _fx_shader_output ".spv")
    # Ray queries are SPIR-V 1.4; the GPUs that have them take it.
    set(_fx_shader_target vulkan1.0)
    if(_fx_shader_variant MATCHES "query$")
        set(_fx_shader_target vulkan1.2)
    endif()
    set(_fx_shader_exact)
    if(_fx_shader_name MATCHES "^(particles|particle_inject|particle_trace|volume|volume_bricks|volume_detail|liquid_.*|ocean|grains|deform|body_probe)\\.comp$")
        set(_fx_shader_exact COMMAND exact_shader "${_fx_shader_output}")
    endif()
    add_custom_command(
            OUTPUT "${_fx_shader_output}"
            COMMAND "${CMAKE_COMMAND}" -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/generated-shaders"
            COMMAND "${FX_GLSLC_EXECUTABLE}" --target-env=${_fx_shader_target} -O ${_fx_shader_defines}
                    "${CMAKE_CURRENT_SOURCE_DIR}/src/backend/Shaders/${_fx_shader_name}"
                    -I "${CMAKE_CURRENT_SOURCE_DIR}/src/backend/Shaders" -o "${_fx_shader_output}"
            ${_fx_shader_exact}
            DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/src/backend/Shaders/${_fx_shader_name}" ${_fx_shader_includes}
            COMMENT "Compiling Vulkan shader ${_fx_shader_name} ${_fx_shader_variant}"
            VERBATIM)
    list(APPEND FX_SHADER_OUTPUTS "${_fx_shader_output}")
endforeach()
unset(_fx_scene_shader)
unset(_fx_shader_target)
unset(_fx_shader_exact)
unset(_fx_shader_defines)
unset(_fx_shader_variant)
unset(_fx_shader_includes)
unset(_fx_shader_base)
unset(_fx_image_format)
unset(_fx_shader_source)
unset(_fx_shader_name)
unset(_fx_shader_output)
unset(_fx_shader_sources)
add_custom_target(FXShaders DEPENDS ${FX_SHADER_OUTPUTS})

option(FX_ADM_CHECK
        "Test the Atmos master files with the ADM libraries of the EBU (fetched, tests only)" OFF)

include(cmake/FXLibraries.cmake)

# Everything except main(): the application and the UI/export tests link the
# same code instead of each listing the sources again. Qt resources stay in
# the executables (a static library would drop their initializers).
include(cmake/FXSources.cmake)
add_library(YosuVFXCore STATIC
        ${FX_BACKEND_SOURCES}
        ${FX_FRONTEND_SOURCES})
add_dependencies(YosuVFXCore FXShaders)
include(cmake/FXSymbols.cmake)
fx_line_symbols(YosuVFXCore)
target_include_directories(YosuVFXCore PUBLIC
        "${CMAKE_CURRENT_SOURCE_DIR}/src"
        "${CMAKE_CURRENT_SOURCE_DIR}/src/frontend"
        ${FFMPEG_INCLUDE_DIRS})
target_link_directories(YosuVFXCore PUBLIC ${FFMPEG_LIBRARY_DIRS})
target_link_libraries(YosuVFXCore PUBLIC
        Qt6::Multimedia Qt6::Network Qt6::Widgets Vulkan::Vulkan ${FFMPEG_LIBRARIES}
        ncnn # backend/Matting
        ${FX_SOFA_LIBRARIES}
        ${FX_AUDIO_PLAYBACK_LIBRARIES}
        ${FX_MEMORY_LIBRARIES}
        ${FX_DIAGNOSTICS_LIBRARIES}
        ${FX_GLSLANG_LIBRARIES})
target_link_libraries(YosuVFXCore PUBLIC ${FX_OCIO_TARGET} FXScene3DLibraries FXOpenVdb FXAlembic)
target_compile_definitions(YosuVFXCore PUBLIC FX_WITH_OCIO=1)
if(WIN32)
    target_link_libraries(YosuVFXCore PUBLIC dwmapi dxgi ole32 oleaut32 winmm)
elseif(APPLE)
    target_link_libraries(YosuVFXCore PUBLIC "-framework CoreMIDI" "-framework CoreFoundation")
endif()
target_compile_features(YosuVFXCore PUBLIC cxx_std_17)

# ufbx is a single C file: point FX_UFBX_ROOT at a checkout that holds
# ufbx.c / ufbx.h to enable FBX import.
set(FX_UFBX_ROOT "" CACHE PATH "Directory with ufbx.c and ufbx.h (FBX import)")
if(FX_UFBX_ROOT AND EXISTS "${FX_UFBX_ROOT}/ufbx.c")
    enable_language(C)
    target_sources(YosuVFXCore PRIVATE "${FX_UFBX_ROOT}/ufbx.c")
    target_include_directories(YosuVFXCore PUBLIC "${FX_UFBX_ROOT}")
    target_compile_definitions(YosuVFXCore PUBLIC FX_WITH_UFBX=1)
    message(STATUS "ufbx: 3D FBX import enabled")
endif()

add_executable(YosuVFX WIN32
        src/main.cpp
        resources/conform.qrc
        resources/scripting.qrc
        resources/branding.qrc
        resources/export_shaders.qrc)
target_link_libraries(YosuVFX PRIVATE YosuVFXCore)
fx_symbol_file(YosuVFX)
target_compile_definitions(YosuVFX PRIVATE FX_VERSION="${PROJECT_VERSION}")
if(WIN32)
    # Product name and version in the executable (Explorer details).
    enable_language(RC)
    configure_file(cmake/YosuVFX.rc.in "${CMAKE_CURRENT_BINARY_DIR}/YosuVFX.rc" @ONLY)
    target_sources(YosuVFX PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/YosuVFX.rc")
endif()
if(MINGW)
    # Compiler runtime that windeployqt does not ship. It copies only what Qt
    # itself needs (libc++, libunwind); ncnn needs libomp.dll (OpenMP) and YosuVFX.exe imports
    # libwinpthread-1.dll (-pthread through TBB and OpenEXR). Every runtime
    # DLL of the toolchain that exists is shipped beside the executable.
    get_filename_component(_fx_compiler_bin "${CMAKE_CXX_COMPILER}" DIRECTORY)
    set(FX_COMPILER_RUNTIME_DLLS "")
    foreach(_fx_runtime IN ITEMS libwinpthread-1.dll libc++.dll libunwind.dll libomp.dll
                                 libgcc_s_seh-1.dll libstdc++-6.dll)
        foreach(_fx_dir IN ITEMS "${_fx_compiler_bin}" "${_fx_compiler_bin}/../x86_64-w64-mingw32/bin")
            if(EXISTS "${_fx_dir}/${_fx_runtime}")
                get_filename_component(_fx_found "${_fx_dir}/${_fx_runtime}" REALPATH)
                list(APPEND FX_COMPILER_RUNTIME_DLLS "${_fx_found}")
                break()
            endif()
        endforeach()
    endforeach()
    if(NOT FX_COMPILER_RUNTIME_DLLS MATCHES "libwinpthread-1.dll")
        message(WARNING "libwinpthread-1.dll was not found next to ${CMAKE_CXX_COMPILER}; "
                        "YosuVFX.exe will not start without it.")
    endif()
    add_custom_command(TARGET YosuVFX POST_BUILD
            COMMAND "${CMAKE_COMMAND}" -E copy_if_different
                    ${FX_COMPILER_RUNTIME_DLLS} "$<TARGET_FILE_DIR:YosuVFX>"
            COMMENT "Copying the compiler runtime beside YosuVFX.exe"
            VERBATIM)
    unset(_fx_compiler_bin)
    unset(_fx_found)
endif()
if(WIN32 AND _fx_vcpkg_installed_dir AND VCPKG_TARGET_TRIPLET)
    file(GLOB _fx_ffmpeg_runtime_dlls
            "${_fx_vcpkg_installed_dir}/${VCPKG_TARGET_TRIPLET}/bin/av*.dll"
            "${_fx_vcpkg_installed_dir}/${VCPKG_TARGET_TRIPLET}/bin/swscale*.dll"
            "${_fx_vcpkg_installed_dir}/${VCPKG_TARGET_TRIPLET}/bin/swresample*.dll")
    # OpenColorIO and its runtime dependencies (yaml-cpp, expat, Imath, zlib ...).
    file(GLOB _fx_vcpkg_runtime_dlls
            "${_fx_vcpkg_installed_dir}/${VCPKG_TARGET_TRIPLET}/bin/*.dll")
    list(FILTER _fx_vcpkg_runtime_dlls EXCLUDE REGEX "usd_ms") # belongs to its add-on (src/addons/usd)
    # vcpkg names the MinGW build of fastfeat "libfastfeat.dll", while
    # libSvtAv1Enc.dll (AV1 export) imports "fastfeat.dll": ship it under
    # both names.
    set(_fx_fastfeat "${_fx_vcpkg_installed_dir}/${VCPKG_TARGET_TRIPLET}/bin/libfastfeat.dll")
    if(EXISTS "${_fx_fastfeat}" AND NOT EXISTS
            "${_fx_vcpkg_installed_dir}/${VCPKG_TARGET_TRIPLET}/bin/fastfeat.dll")
        file(MAKE_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/runtime-fixups")
        file(COPY_FILE "${_fx_fastfeat}" "${CMAKE_CURRENT_BINARY_DIR}/runtime-fixups/fastfeat.dll"
                ONLY_IF_DIFFERENT)
        list(APPEND _fx_vcpkg_runtime_dlls "${CMAKE_CURRENT_BINARY_DIR}/runtime-fixups/fastfeat.dll")
    endif()
endif()
if(WIN32)
    add_custom_command(TARGET YosuVFX POST_BUILD
            COMMAND "${CMAKE_COMMAND}" -E copy_if_different
                    $<TARGET_RUNTIME_DLLS:YosuVFX>
                    "$<TARGET_FILE_DIR:YosuVFX>"
            COMMAND_EXPAND_LISTS
            COMMENT "Copying runtime DLL dependencies beside YosuVFX.exe"
            VERBATIM)
    if(_fx_ffmpeg_runtime_dlls)
        add_custom_command(TARGET YosuVFX POST_BUILD
                COMMAND "${CMAKE_COMMAND}" -E copy_if_different
                        ${_fx_ffmpeg_runtime_dlls}
                        "$<TARGET_FILE_DIR:YosuVFX>"
                COMMAND_EXPAND_LISTS
                VERBATIM)
    endif()
    if(_fx_vcpkg_runtime_dlls)
        add_custom_command(TARGET YosuVFX POST_BUILD
                COMMAND "${CMAKE_COMMAND}" -E copy_if_different
                        ${_fx_vcpkg_runtime_dlls}
                        "$<TARGET_FILE_DIR:YosuVFX>"
                COMMAND_EXPAND_LISTS
                VERBATIM)
    endif()
endif()
target_compile_features(YosuVFX PRIVATE cxx_std_17)
if(APPLE)
    if(NOT CMAKE_OSX_DEPLOYMENT_TARGET)
        set(CMAKE_OSX_DEPLOYMENT_TARGET 13.0)
    endif()
    configure_file(packaging/macos/Info.plist.in "${CMAKE_CURRENT_BINARY_DIR}/Info.plist" @ONLY)
    set(_fx_bundle_icons assets/branding/YosuVFX.icns assets/branding/YosuVFXProject.icns)
    target_sources(YosuVFX PRIVATE ${_fx_bundle_icons})
    set_source_files_properties(${_fx_bundle_icons} PROPERTIES MACOSX_PACKAGE_LOCATION Resources)
    set_target_properties(YosuVFX PROPERTIES
            MACOSX_BUNDLE TRUE
            MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_BINARY_DIR}/Info.plist"
            INSTALL_RPATH "@executable_path/../Frameworks")
endif()

if(WIN32)
    get_filename_component(_fx_qt_bin "${Qt6_DIR}/../../../bin" ABSOLUTE)
    find_program(FX_WINDEPLOYQT_EXECUTABLE NAMES windeployqt.exe HINTS "${_fx_qt_bin}")
    if(NOT FX_WINDEPLOYQT_EXECUTABLE)
        message(FATAL_ERROR "windeployqt.exe was not found in the selected Qt installation.")
    endif()
    # No media plugins and no FFmpeg of Qt: only QAudioSink and QAudioSource are used, which
    # speak WASAPI themselves. The plugins would load Direct3D and Media Foundation with the
    # first question for an audio device. No network either.
    set(FX_WINDEPLOYQT_OPTIONS --force --no-translations --no-compiler-runtime --no-ffmpeg --verbose 0
            --skip-plugin-types "multimedia,networkinformation,tls,generic"
            --no-system-d3d-compiler --no-system-dxc-compiler --no-opengl-sw)
    list(JOIN FX_WINDEPLOYQT_OPTIONS " " FX_WINDEPLOYQT_OPTIONS_TEXT)
    add_custom_target(YosuVFXDeploy ALL
            COMMAND "${FX_WINDEPLOYQT_EXECUTABLE}" ${FX_WINDEPLOYQT_OPTIONS}
                    --dir "$<TARGET_FILE_DIR:YosuVFX>" "$<TARGET_FILE:YosuVFX>"
            DEPENDS YosuVFX
            COMMENT "Deploying Qt runtime beside YosuVFX.exe"
            VERBATIM)
endif()
include(cmake/FXPackage.cmake)
include(CTest)
if(BUILD_TESTING)
    include(tests/FXTests.cmake)
endif()

