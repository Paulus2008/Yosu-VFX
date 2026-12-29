# LLVM-MinGW has no pthread_mutex_t without winpthreads.
vcpkg_from_github(
    OUT_SOURCE_PATH SOURCE_PATH
    REPO alembic/alembic
    REF "${VERSION}"
    SHA512 26562e0120e499920250fb54b1c1a834bcb9229464d7377f02900abae443299c6b28b72519972639a264749b11c9809b04b666473615f727c227553f66f2af8c
    PATCHES
        std-mutex.diff
)

vcpkg_cmake_configure(
    SOURCE_PATH "${SOURCE_PATH}"
    OPTIONS
        -DALEMBIC_SHARED_LIBS=ON
        -DUSE_BINARIES=OFF
        -DUSE_TESTS=OFF
        -DALEMBIC_DEBUG_WARNINGS_AS_ERRORS=OFF
)
vcpkg_cmake_install()
vcpkg_cmake_config_fixup(CONFIG_PATH lib/cmake/Alembic)
file(REMOVE_RECURSE "${CURRENT_PACKAGES_DIR}/debug/include" "${CURRENT_PACKAGES_DIR}/debug/share")
vcpkg_install_copyright(FILE_LIST "${SOURCE_PATH}/LICENSE.txt")
