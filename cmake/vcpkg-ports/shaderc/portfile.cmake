# Only the program glslc, which compiles the shaders while Yosu VFX is built. The official port
# links the glslang of vcpkg, which is a DLL here and does not show what shaderc needs of it.

set(VCPKG_POLICY_EMPTY_INCLUDE_FOLDER enabled)
set(VCPKG_BUILD_TYPE release)
set(VCPKG_LIBRARY_LINKAGE static) # everything inside the one program

vcpkg_from_github(
    OUT_SOURCE_PATH SOURCE_PATH
    REPO google/shaderc
    REF "v${VERSION}"
    SHA512 733f85a83db4b71814c7f251c44e6010b485ed03d7e2389db5c14f8426942bebf6c95a35e5eaef80e51c29f8efa28cc0577226344630a427553200c6a87349ec
    HEAD_REF main
    PATCHES
        disable-update-version.patch
)
vcpkg_from_github(
    OUT_SOURCE_PATH GLSLANG_PATH
    REPO KhronosGroup/glslang
    REF "16.7.0"
    SHA512 e284ecc08e6afabd66d7c93236320e78272daac91c59618b52495351c91b0e33f3340cf5b541bae3974f1a6f969bf1ff9d933c75d8e9503d704e9ddecb867826
    HEAD_REF main
)
configure_file("${CMAKE_CURRENT_LIST_DIR}/build-version.inc" "${SOURCE_PATH}/glslc/src/build-version.inc")

vcpkg_find_acquire_program(PYTHON3)
get_filename_component(PYTHON3_EXE_PATH "${PYTHON3}" DIRECTORY)
vcpkg_add_to_path(PREPEND "${PYTHON3_EXE_PATH}")

vcpkg_cmake_configure(
    SOURCE_PATH "${SOURCE_PATH}"
    OPTIONS
        "-DCMAKE_PROJECT_INCLUDE=${CMAKE_CURRENT_LIST_DIR}/spirv-tools.cmake"
        "-Dspirv-tools_SOURCE_DIR=${CURRENT_INSTALLED_DIR}"
        "-DSHADERC_GLSLANG_DIR=${GLSLANG_PATH}"
        -DSHADERC_ENABLE_EXAMPLES=OFF
        -DSHADERC_SKIP_TESTS=ON
        -DSHADERC_SKIP_INSTALL=ON
        -DSKIP_GLSLANG_INSTALL=ON
        -DGLSLANG_ENABLE_INSTALL=OFF
        -DGLSLANG_TESTS=OFF
        -DENABLE_GLSLANG_BINARIES=OFF
)
vcpkg_cmake_build(TARGET glslc_exe)
vcpkg_copy_tools(TOOL_NAMES glslc SEARCH_DIR "${CURRENT_BUILDTREES_DIR}/${TARGET_TRIPLET}-rel/glslc")
vcpkg_install_copyright(FILE_LIST "${SOURCE_PATH}/LICENSE" "${GLSLANG_PATH}/LICENSE.txt")
