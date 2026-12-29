# The core alone. Its classes are exported; the grid templates are instantiated in the
# program, so nothing of them has to cross the border of the DLL. The project links it by
# path (cmake/FXLibraries.cmake), so there is no CMake package here.
vcpkg_from_github(
    OUT_SOURCE_PATH SOURCE_PATH
    REPO AcademySoftwareFoundation/openvdb
    REF "v${VERSION}"
    SHA512 67b859bf77c53e68116faa7915bb6a5a50a8cff10435762890e13348625e8aebdb6661b722017632471648afe31e2f9d4cd2e18456c728192bfd0accd70a40ef
    PATCHES
        fix_cmake.patch
)
file(REMOVE "${SOURCE_PATH}/cmake/FindTBB.cmake" "${SOURCE_PATH}/cmake/FindBlosc.cmake")

vcpkg_cmake_configure(
    SOURCE_PATH "${SOURCE_PATH}"
    OPTIONS
        -DOPENVDB_BUILD_UNITTESTS=OFF
        -DOPENVDB_BUILD_PYTHON_MODULE=OFF
        -DOPENVDB_BUILD_VDB_PRINT=OFF
        -DOPENVDB_CORE_STATIC=OFF
        -DOPENVDB_CORE_SHARED=ON
        -DOPENVDB_USE_DELAYED_LOADING=OFF
        -DOPENVDB_INSTALL_CMAKE_MODULES=OFF
        -DUSE_BLOSC=ON
        -DUSE_ZLIB=ON
        -DUSE_EXR=OFF
        -DUSE_IMATH_HALF=OFF
        -DUSE_PKGCONFIG=OFF
        -DUSE_EXPLICIT_INSTANTIATION=OFF
)
vcpkg_cmake_install()
file(REMOVE_RECURSE "${CURRENT_PACKAGES_DIR}/debug/include" "${CURRENT_PACKAGES_DIR}/debug/share" "${CURRENT_PACKAGES_DIR}/lib/cmake" "${CURRENT_PACKAGES_DIR}/debug/lib/cmake")
vcpkg_install_copyright(FILE_LIST "${SOURCE_PATH}/LICENSE")
