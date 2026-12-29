# The core as one DLL. USD finds its schemas in "usd/" beside that DLL, so they are installed
# there (bin/usd) and copied along by the project (cmake/FXLibraries.cmake).
set(VCPKG_POLICY_DLLS_WITHOUT_LIBS enabled)
vcpkg_check_linkage(ONLY_DYNAMIC_LIBRARY)

vcpkg_from_github(
    OUT_SOURCE_PATH SOURCE_PATH
    REPO PixarAnimationStudios/OpenUSD
    REF "v${VERSION}"
    SHA512 515911bb5dcd18511115855ba10dc0578cfd2104e124bd838c9cb5727901d1188ed5ee215ac9e5a47cfef62a178aeb6972e6a7e3d15bb9d166454830e8ddcca0
    PATCHES
        llvm-mingw.diff # OpenUSD supports only MSVC on Windows
)

vcpkg_cmake_configure(
    SOURCE_PATH "${SOURCE_PATH}"
    OPTIONS
        -DPXR_BUILD_MONOLITHIC=ON
        -DPXR_ENABLE_PYTHON_SUPPORT=OFF
        -DPXR_BUILD_IMAGING=OFF
        -DPXR_BUILD_USD_IMAGING=OFF
        -DPXR_BUILD_USDVIEW=OFF
        -DPXR_BUILD_EXEC=OFF
        -DPXR_BUILD_USD_TOOLS=OFF
        -DPXR_BUILD_TESTS=OFF
        -DPXR_BUILD_EXAMPLES=OFF
        -DPXR_BUILD_TUTORIALS=OFF
        -DPXR_BUILD_DOCUMENTATION=OFF
        -DPXR_ENABLE_MATERIALX_SUPPORT=OFF
        -DPXR_ENABLE_OPENVDB_SUPPORT=OFF
        -DPXR_BUILD_ALEMBIC_PLUGIN=OFF
        -DPXR_BUILD_DRACO_PLUGIN=OFF
)
vcpkg_cmake_install()

foreach(config IN ITEMS "" "/debug")
    set(root "${CURRENT_PACKAGES_DIR}${config}")
    if(NOT EXISTS "${root}/lib")
        continue()
    endif()
    file(MAKE_DIRECTORY "${root}/bin")
    file(GLOB libraries "${root}/lib/*usd_ms*.dll")
    foreach(library IN LISTS libraries)
        get_filename_component(name "${library}" NAME)
        file(RENAME "${library}" "${root}/bin/${name}")
    endforeach()
    # The description of the libraries, then that of the plugins.
    file(COPY "${root}/lib/usd" "${root}/plugin/usd" DESTINATION "${root}/bin")
    file(GLOB_RECURSE import_libraries "${root}/bin/usd/*.lib" "${root}/bin/usd/*.a")
    if(import_libraries)
        file(REMOVE ${import_libraries})
    endif()
    file(REMOVE_RECURSE "${root}/lib/usd" "${root}/plugin" "${root}/cmake" "${root}/pxrConfig.cmake")
endforeach()
file(REMOVE_RECURSE "${CURRENT_PACKAGES_DIR}/debug/include" "${CURRENT_PACKAGES_DIR}/debug/share")
vcpkg_install_copyright(FILE_LIST "${SOURCE_PATH}/LICENSE.txt")
