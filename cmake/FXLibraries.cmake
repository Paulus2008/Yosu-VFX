# The libraries for pictures, 3D and simulations, all from vcpkg (vcpkg.json, overlay ports
# in cmake/vcpkg-ports) and all as DLLs: what is linked here lies beside the program and in
# the installer, found from the import tables (FXPackage.cmake).
#
#   FX_OCIO_TARGET       OpenColorIO
#   FXScene3DLibraries   OpenEXR, Clipper2, CDT, Jolt
#   FXOpenVdb            .vdb volumes
#   FXAlembic            .abc meshes
# OpenUSD belongs to an add-on only (src/addons/usd).
#
# The code asks with FX_WITH_OCIO, FX_WITH_OPENEXR, FX_WITH_OPENVDB and FX_WITH_ALEMBIC: a test that links only some of its sources goes without them.

set(_fx_prefix "${_fx_vcpkg_installed_dir}/${VCPKG_TARGET_TRIPLET}")
if(NOT VCPKG_TARGET_TRIPLET OR NOT EXISTS "${_fx_prefix}")
    message(FATAL_ERROR "No vcpkg packages at '${_fx_prefix}': configure with the vcpkg toolchain "
            "or name the triplet (BUILD.md).")
endif()
# Build trees without the toolchain find the packages as well.
list(APPEND CMAKE_PREFIX_PATH "${_fx_prefix}")

find_package(OpenColorIO CONFIG REQUIRED)
set(FX_OCIO_TARGET OpenColorIO::OpenColorIO)

find_package(TBB CONFIG REQUIRED)
find_package(OpenEXR CONFIG REQUIRED)
find_package(Clipper2 CONFIG REQUIRED) # polygon offsets of extruded text
find_package(CDT CONFIG REQUIRED)      # its triangulation, headers only
find_package(Jolt CONFIG REQUIRED)     # rigid bodies

add_library(FXScene3DLibraries INTERFACE)
target_link_libraries(FXScene3DLibraries INTERFACE OpenEXR::OpenEXR Clipper2::Clipper2 CDT::CDT $<LINK_ONLY:Jolt::Jolt>)
target_compile_definitions(FXScene3DLibraries INTERFACE FX_WITH_OPENEXR=1)

# The headers of Jolt want the defines and the AVX2 flags the library was built with. Only
# RigidWorld.cpp includes them, so only that file gets the flags.
foreach(_fx_kind IN ITEMS COMPILE_DEFINITIONS COMPILE_OPTIONS INCLUDE_DIRECTORIES)
    get_target_property(_fx_jolt Jolt::Jolt INTERFACE_${_fx_kind})
    if(_fx_jolt)
        set_source_files_properties("${CMAKE_CURRENT_SOURCE_DIR}/src/backend/Simulation/Rigid/RigidWorld.cpp"
                PROPERTIES ${_fx_kind} "${_fx_jolt}")
    endif()
endforeach()
unset(_fx_jolt)
unset(_fx_kind)

# fx_library(<name> <file>): a library whose port has no CMake package.
function(fx_library name file)
    find_library(FX_${name}_LIBRARY NAMES ${file} lib${file} HINTS "${_fx_prefix}/lib" NO_DEFAULT_PATH REQUIRED)
    add_library(FX${name} INTERFACE)
    target_link_libraries(FX${name} INTERFACE "${FX_${name}_LIBRARY}")
    target_include_directories(FX${name} SYSTEM INTERFACE "${_fx_prefix}/include")
endfunction()

fx_library(OpenVdb openvdb)
target_link_libraries(FXOpenVdb INTERFACE TBB::tbb)
target_compile_definitions(FXOpenVdb INTERFACE FX_WITH_OPENVDB=1 OPENVDB_DLL)

fx_library(Alembic Alembic)
target_link_libraries(FXAlembic INTERFACE Imath::Imath)
target_compile_definitions(FXAlembic INTERFACE FX_WITH_ALEMBIC=1 ALEMBIC_DLL)

unset(_fx_prefix)
