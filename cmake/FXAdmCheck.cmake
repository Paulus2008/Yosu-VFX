# The open ADM implementations of the EBU, for adm_conformance_tests only:
# libadm (reads and checks the document) and libbw64 (the container), both
# Apache 2.0. Nothing of them goes into the program.
#
# They need Boost headers, kept apart from the packages of the program:
#   vcpkg install --x-manifest-root=tests/Export/Adm --x-install-root=build-deps/adm
#
# Targets: adm, FXBw64

include(FetchContent)
file(GLOB _fx_adm_boost "${CMAKE_CURRENT_SOURCE_DIR}/build-deps/adm/*/include/boost/version.hpp")
if(_fx_adm_boost)
    list(GET _fx_adm_boost 0 _fx_adm_boost)
    get_filename_component(_fx_adm_boost "${_fx_adm_boost}/../.." ABSOLUTE)
    set(Boost_INCLUDE_DIR "${_fx_adm_boost}" CACHE PATH "Boost headers for libadm")
endif()
FetchContent_Declare(ebu_libadm
        GIT_REPOSITORY https://github.com/ebu/libadm.git
        GIT_TAG 1f3e87dc37736ed42104969f00b6c4cbd43221e6) # 0.14.0
FetchContent_Declare(ebu_libbw64
        GIT_REPOSITORY https://github.com/ebu/libbw64.git
        GIT_TAG 3a43f909f7e8f6bef93403816e9b73b8bfa5a133 # 0.10.0
        SOURCE_SUBDIR none) # headers only
FetchContent_MakeAvailable(ebu_libadm ebu_libbw64)
add_library(FXBw64 INTERFACE)
target_include_directories(FXBw64 SYSTEM INTERFACE "${ebu_libbw64_SOURCE_DIR}/include")
