# The USD add-on: yosu_usd with OpenUSD, in addons/usd beside the program, which
# is delivered without it (Scene3D/Import/UsdAddon.cpp loads it).
#   yosu_usd               the library, ready to use in the build tree
#   package_usd_addon      <build>/package/YosuVFX-USD-Addon-<version>.zip, to unpack into the
#                          program folder
set(_prefix "${_fx_vcpkg_installed_dir}/${VCPKG_TARGET_TRIPLET}")
find_library(FX_OpenUsd_LIBRARY NAMES usd_ms libusd_ms HINTS "${_prefix}/lib" NO_DEFAULT_PATH REQUIRED)

add_library(yosu_usd MODULE UsdImporter.cpp)
set(_folder "${CMAKE_BINARY_DIR}/addons/usd")
set_target_properties(yosu_usd PROPERTIES PREFIX "" AUTOMOC OFF LIBRARY_OUTPUT_DIRECTORY "${_folder}")
target_include_directories(yosu_usd SYSTEM PRIVATE "${_prefix}/include")
target_link_libraries(yosu_usd PRIVATE YosuVFXCore "${FX_OpenUsd_LIBRARY}" TBB::tbb)
fx_line_symbols(yosu_usd)
if(WIN32)
    target_link_libraries(yosu_usd PRIVATE ws2_32 dbghelp shlwapi)
    set(_library "${_prefix}/bin/libusd_ms.dll")
else()
    set(_library "${FX_OpenUsd_LIBRARY}")
endif()
# OpenUSD finds its schemas in usd/ beside its library.
add_custom_command(TARGET yosu_usd POST_BUILD
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${_library}" "${_folder}"
        COMMAND "${CMAKE_COMMAND}" -E copy_directory_if_different "${_prefix}/bin/usd" "${_folder}/usd"
        COMMAND "${CMAKE_COMMAND}" -E copy_directory_if_different "${CMAKE_CURRENT_SOURCE_DIR}/licenses" "${_folder}/licenses"
        COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${CMAKE_SOURCE_DIR}/LICENSE" "${_folder}/licenses"
        COMMENT "Putting OpenUSD beside its add-on"
        VERBATIM)

set(_stage "${FX_PACKAGE_DIR}/usd-addon")
set(_zip "${FX_PACKAGE_DIR}/YosuVFX-USD-Addon-${PROJECT_VERSION}.zip")
add_custom_target(package_usd_addon
        COMMAND "${CMAKE_COMMAND}" -E rm -rf "${_stage}"
        COMMAND "${CMAKE_COMMAND}" -E copy_directory "${_folder}" "${_stage}/addons/usd"
        COMMAND neutral_paths "${_stage}"
        COMMAND "${CMAKE_COMMAND}" -E chdir "${_stage}" "${CMAKE_COMMAND}" -E tar cf "${_zip}" --format=zip addons
        DEPENDS yosu_usd neutral_paths
        COMMENT "Making YosuVFX-USD-Addon-${PROJECT_VERSION}.zip"
        VERBATIM)
