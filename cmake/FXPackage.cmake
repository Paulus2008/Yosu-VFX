# What the program is delivered with, and how the package is made.
#
#   FXProgramFiles     resources/, licenses/ and docs/ beside the programs of the build tree
#                      (backend/Files/ProgramFiles.h is where they are looked for)
#   install            the same tree with the program, its libraries and Qt's plugins
#   package_stage      installs into <build>/package/stage and checks it (CheckPackage.cmake)
#   package_installer  Windows: YosuVFX-<version>-Setup.exe (Qt Installer Framework)
#                      macOS: YosuVFX-<version>.dmg

if(POLICY CMP0177)
    cmake_policy(SET CMP0177 NEW) # install() tidies its destinations
endif()

# --- Program files -----------------------------------------------------------------

set(FX_MODEL_FILES
        "${CMAKE_CURRENT_SOURCE_DIR}/resources/models/modnet.param"
        "${CMAKE_CURRENT_SOURCE_DIR}/resources/models/modnet.bin"
        "${CMAKE_CURRENT_SOURCE_DIR}/resources/models/README.txt")
file(GLOB_RECURSE FX_SOUND_FILES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/resources/audio/library/*.flac")
file(GLOB FX_LICENCE_FILES CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/licenses/*")
set(FX_EULA_FILES "${CMAKE_CURRENT_SOURCE_DIR}/LICENSE" "${CMAKE_CURRENT_SOURCE_DIR}/packaging/EULA.txt" "${CMAKE_CURRENT_SOURCE_DIR}/packaging/EULA_de.txt")

set(_fx_generated "${CMAKE_CURRENT_BINARY_DIR}/generated-documents")
file(MAKE_DIRECTORY "${_fx_generated}")
set(FX_NOTICES "${_fx_generated}/THIRD_PARTY_NOTICES.html")
set(_fx_ifw_version "")
if(WIN32)
    file(GLOB _fx_ifw_dirs "${Qt6_DIR}/../../../../../Tools/QtInstallerFramework/*/bin" "${CMAKE_CURRENT_SOURCE_DIR}/.deps/ifw/Tools/QtInstallerFramework/*/bin")
    find_program(FX_BINARYCREATOR_EXECUTABLE NAMES binarycreator HINTS ${_fx_ifw_dirs})
    if(FX_BINARYCREATOR_EXECUTABLE MATCHES "QtInstallerFramework/([0-9.]+)/")
        set(_fx_ifw_version "${CMAKE_MATCH_1}")
    endif()
endif()
add_custom_command(OUTPUT "${FX_NOTICES}"
        COMMAND "${CMAKE_COMMAND}" "-DCOMPONENTS=${CMAKE_CURRENT_SOURCE_DIR}/licenses/components.json"
                "-DPORTS=${_fx_vcpkg_installed_dir}/${VCPKG_TARGET_TRIPLET}/share" "-DOUTPUT=${FX_NOTICES}" "-DIFW_VERSION=${_fx_ifw_version}"
                -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/WriteNotices.cmake"
        DEPENDS licenses/components.json cmake/WriteNotices.cmake
        COMMENT "Writing the third party notices"
        VERBATIM)
set(FX_KEYS_PAGE "${_fx_generated}/Shortcuts.html")
add_custom_command(OUTPUT "${FX_KEYS_PAGE}"
        COMMAND "${CMAKE_COMMAND}" "-DKEYS=${CMAKE_CURRENT_SOURCE_DIR}/config/shortcuts.json" "-DOUTPUT=${FX_KEYS_PAGE}"
                -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/WriteShortcuts.cmake"
        DEPENDS config/shortcuts.json cmake/WriteShortcuts.cmake
        COMMENT "Writing the list of keys"
        VERBATIM)
set(FX_DOCUMENT_FILES "${CMAKE_CURRENT_SOURCE_DIR}/docs/UserGuide.html" "${FX_KEYS_PAGE}")

# fx_program_files(<folder> <file>...): beside the programs of the build tree, and in the package.
if(APPLE)
    set(FX_DATA_DESTINATION "YosuVFX.app/Contents/Resources")
else()
    set(FX_DATA_DESTINATION ".")
endif()
set(FX_PROGRAM_FILE_STAMPS "")
function(fx_program_files folder)
    string(REPLACE "/" "-" _name "${folder}")
    set(_stamp "${CMAKE_CURRENT_BINARY_DIR}/CMakeFiles/program-files-${_name}.stamp")
    add_custom_command(OUTPUT "${_stamp}"
            COMMAND "${CMAKE_COMMAND}" -E make_directory "${CMAKE_CURRENT_BINARY_DIR}/${folder}"
            COMMAND "${CMAKE_COMMAND}" -E copy_if_different ${ARGN} "${CMAKE_CURRENT_BINARY_DIR}/${folder}"
            COMMAND "${CMAKE_COMMAND}" -E touch "${_stamp}"
            DEPENDS ${ARGN}
            COMMENT "Copying ${folder}"
            VERBATIM)
    install(FILES ${ARGN} DESTINATION "${FX_DATA_DESTINATION}/${folder}")
    set(FX_PROGRAM_FILE_STAMPS ${FX_PROGRAM_FILE_STAMPS} "${_stamp}" PARENT_SCOPE)
endfunction()
fx_program_files(resources/shaders ${FX_SHADER_OUTPUTS})
fx_program_files(resources/models ${FX_MODEL_FILES})
set(_fx_sound_folders "")
foreach(_file IN LISTS FX_SOUND_FILES)
    get_filename_component(_folder "${_file}" DIRECTORY)
    file(RELATIVE_PATH _folder "${CMAKE_CURRENT_SOURCE_DIR}" "${_folder}")
    list(APPEND _fx_sound_folders "${_folder}")
    list(APPEND "_fx_sounds_${_folder}" "${_file}")
endforeach()
list(REMOVE_DUPLICATES _fx_sound_folders)
foreach(_folder IN LISTS _fx_sound_folders)
    fx_program_files("${_folder}" ${_fx_sounds_${_folder}})
endforeach()
file(GLOB FX_EXAMPLE_SCRIPTS CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/resources/scripting/examples/*.py")
fx_program_files(resources/scripting ${FX_EXAMPLE_SCRIPTS})
fx_program_files(resources "${CMAKE_CURRENT_SOURCE_DIR}/config/shortcuts.json")
fx_program_files(licenses ${FX_LICENCE_FILES} ${FX_EULA_FILES} "${FX_NOTICES}")
fx_program_files(docs ${FX_DOCUMENT_FILES})
add_custom_target(FXProgramFiles DEPENDS ${FX_PROGRAM_FILE_STAMPS})
add_dependencies(FXProgramFiles FXShaders)
add_dependencies(YosuVFX FXProgramFiles)

# --- Tools that write files of the source tree (built on request only) ---------------

add_executable(make_sound_library EXCLUDE_FROM_ALL tools/sound_library/main.cpp ${FX_AUDIO_SYNTHESIS_SOURCES})
target_link_libraries(make_sound_library PRIVATE YosuVFXCore)

add_executable(render_project EXCLUDE_FROM_ALL tools/project_render/main.cpp
        resources/conform.qrc resources/scripting.qrc resources/branding.qrc resources/export_shaders.qrc)
target_link_libraries(render_project PRIVATE YosuVFXCore)
add_dependencies(render_project FXProgramFiles)

find_package(Qt6 6.12.0 EXACT QUIET OPTIONAL_COMPONENTS Svg)
if(TARGET Qt6::Svg)
    add_executable(make_icons EXCLUDE_FROM_ALL tools/icons/main.cpp)
    target_link_libraries(make_icons PRIVATE Qt6::Svg Qt6::Gui)
    target_compile_features(make_icons PRIVATE cxx_std_17)
endif()

# --- The installed tree --------------------------------------------------------------

get_filename_component(_fx_qt_root "${Qt6_DIR}/../../.." ABSOLUTE)
set(FX_RELEASE_NAME "YosuVFX-${PROJECT_VERSION}")
set(FX_PACKAGE_DIR "${CMAKE_CURRENT_BINARY_DIR}/package")
if(WIN32)
    install(TARGETS YosuVFX RUNTIME DESTINATION .)
    install(FILES "$<TARGET_FILE_DIR:YosuVFX>/YosuVFX.pdb" DESTINATION . OPTIONAL) # names in crash reports
    # Only the libraries the program needs, found from its import tables: they lie beside it
    # in the build tree.
    install(CODE "
        file(GET_RUNTIME_DEPENDENCIES
                EXECUTABLES \"$<TARGET_FILE:YosuVFX>\"
                RESOLVED_DEPENDENCIES_VAR _needed
                UNRESOLVED_DEPENDENCIES_VAR _unknown
                PRE_EXCLUDE_REGEXES \"^api-ms-\" \"^ext-ms-\"
                POST_EXCLUDE_REGEXES \"[/\\\\\\\\][Ww][Ii][Nn][Dd][Oo][Ww][Ss][/\\\\\\\\]\")
        file(INSTALL \${_needed} DESTINATION \"\${CMAKE_INSTALL_PREFIX}\")
        foreach(_name IN LISTS _unknown)
            message(STATUS \"Left to Windows: \${_name}\")
        endforeach()
        execute_process(COMMAND \"${FX_WINDEPLOYQT_EXECUTABLE}\" ${FX_WINDEPLOYQT_OPTIONS_TEXT}
                --dir \"\${CMAKE_INSTALL_PREFIX}\" \"\${CMAKE_INSTALL_PREFIX}/YosuVFX.exe\"
                COMMAND_ERROR_IS_FATAL ANY)")
elseif(APPLE)
    install(TARGETS YosuVFX BUNDLE DESTINATION .)
    # Vulkan on Metal: the loader, MoltenVK, and the description that leads from one to the other.
    find_library(FX_MOLTENVK_LIBRARY NAMES MoltenVK HINTS "$ENV{VULKAN_SDK}/lib" REQUIRED)
    find_program(FX_MACDEPLOYQT_EXECUTABLE NAMES macdeployqt HINTS "${_fx_qt_root}/bin" REQUIRED)
    get_filename_component(_fx_loader "${Vulkan_LIBRARY}" REALPATH)
    install(FILES "${_fx_loader}" DESTINATION YosuVFX.app/Contents/Frameworks RENAME libvulkan.1.dylib)
    install(FILES "${FX_MOLTENVK_LIBRARY}" DESTINATION YosuVFX.app/Contents/Frameworks)
    install(FILES packaging/macos/MoltenVK_icd.json DESTINATION YosuVFX.app/Contents/Resources/vulkan/icd.d)
    set(FX_CODESIGN_IDENTITY "-" CACHE STRING "Identity for codesign; - signs ad hoc (runs on this Mac only)")
    install(CODE "
        set(_app \"\${CMAKE_INSTALL_PREFIX}/YosuVFX.app\")
        execute_process(COMMAND \"${FX_MACDEPLOYQT_EXECUTABLE}\" \"\${_app}\" COMMAND_ERROR_IS_FATAL ANY)
        # Sound needs no media plugin, and Qt's would bring a second FFmpeg.
        file(REMOVE_RECURSE \"\${_app}/Contents/PlugIns/multimedia\")
        execute_process(COMMAND codesign --force --deep --options runtime --timestamp=none
                --entitlements \"${CMAKE_CURRENT_SOURCE_DIR}/packaging/macos/entitlements.plist\"
                --sign \"${FX_CODESIGN_IDENTITY}\" \"\${_app}\" COMMAND_ERROR_IS_FATAL ANY)")
else()
    install(TARGETS YosuVFX RUNTIME DESTINATION .)
endif()

add_executable(neutral_paths tools/neutral_paths/main.cpp) # the name of the builder stays out of the package
target_compile_features(neutral_paths PRIVATE cxx_std_17)
target_link_options(neutral_paths PRIVATE $<$<BOOL:${MINGW}>:-static>)
set(FX_STAGE_DIR "${FX_PACKAGE_DIR}/stage")
set(FX_STAGE_STAMP "${FX_PACKAGE_DIR}/stage.stamp")
if(WIN32)
    set(FX_SOUNDS_DIR "${FX_PACKAGE_DIR}/stage-sounds") # the setup lets the user leave it out
endif()
add_custom_command(OUTPUT "${FX_STAGE_STAMP}"
        COMMAND "${CMAKE_COMMAND}" -E rm -rf "${FX_STAGE_DIR}"
        COMMAND "${CMAKE_COMMAND}" --install "${CMAKE_CURRENT_BINARY_DIR}" --prefix "${FX_STAGE_DIR}"
        COMMAND neutral_paths "${FX_STAGE_DIR}"
        COMMAND "${CMAKE_COMMAND}" "-DSTAGE=${FX_STAGE_DIR}" "-DPLATFORM=$<IF:$<PLATFORM_ID:Darwin>,macOS,Windows>"
                "-DSOUNDS=${FX_SOUNDS_DIR}"
                -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/CheckPackage.cmake"
        COMMAND "${CMAKE_COMMAND}" -E touch "${FX_STAGE_STAMP}"
        DEPENDS YosuVFX neutral_paths FXProgramFiles ${FX_PROGRAM_FILE_STAMPS} "${CMAKE_CURRENT_BINARY_DIR}/cmake_install.cmake"
                "${CMAKE_CURRENT_SOURCE_DIR}/cmake/CheckPackage.cmake"
        COMMENT "Installing into ${FX_STAGE_DIR} and checking it"
        VERBATIM)
add_custom_target(package_stage DEPENDS "${FX_STAGE_STAMP}")

add_subdirectory(src/addons/usd) # delivered on its own: package_usd_addon

# --- The installer -------------------------------------------------------------------

if(WIN32)
    find_program(FX_ARCHIVEGEN_EXECUTABLE NAMES archivegen HINTS ${_fx_ifw_dirs})
    find_program(FX_LRELEASE_EXECUTABLE NAMES lrelease HINTS "${_fx_qt_root}/bin")
    if(FX_BINARYCREATOR_EXECUTABLE AND FX_ARCHIVEGEN_EXECUTABLE AND FX_LRELEASE_EXECUTABLE)
        string(TIMESTAMP FX_RELEASE_DATE "%Y-%m-%d")
        set(_fx_ifw "${FX_PACKAGE_DIR}/installer")
        set(_fx_ifw_meta "${_fx_ifw}/packages/com.yosuvfx.app/meta")
        set(_fx_ifw_data "${_fx_ifw}/packages/com.yosuvfx.app/data")
        set(_fx_ifw_sounds "${_fx_ifw}/packages/com.yosuvfx.sounds")
        set(ApplicationsDirX64 "@ApplicationsDirX64@") # a name of the installer, not one of CMake
        configure_file(packaging/windows/config.xml.in "${_fx_ifw}/config/config.xml")
        configure_file(packaging/windows/package.xml.in "${_fx_ifw_meta}/package.xml")
        configure_file(packaging/windows/sounds.xml.in "${_fx_ifw_sounds}/meta/package.xml")
        # Side by side, each a step of its own with a line on the screen.
        set(FX_PACKAGE_PARTS 8)
        set(_fx_parts "")
        foreach(_part RANGE 1 ${FX_PACKAGE_PARTS})
            set(_file "${FX_PACKAGE_DIR}/parts/program-${_part}.7z")
            add_custom_command(OUTPUT "${_file}"
                    COMMAND "${CMAKE_COMMAND}" "-DSTAGE=${FX_STAGE_DIR}" -DPART=${_part} -DPARTS=${FX_PACKAGE_PARTS}
                            "-DPACKER=${FX_ARCHIVEGEN_EXECUTABLE}" "-DOUTPUT=${_file}"
                            -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/PackPart.cmake"
                    DEPENDS "${FX_STAGE_STAMP}" cmake/PackPart.cmake
                    COMMENT "Packing part ${_part} of ${FX_PACKAGE_PARTS}"
                    VERBATIM)
            list(APPEND _fx_parts "${_file}")
        endforeach()
        set(_fx_sounds "${FX_PACKAGE_DIR}/parts/sounds.7z")
        add_custom_command(OUTPUT "${_fx_sounds}"
                COMMAND "${CMAKE_COMMAND}" "-DSTAGE=${FX_SOUNDS_DIR}" -DPART=1 -DPARTS=1
                        "-DPACKER=${FX_ARCHIVEGEN_EXECUTABLE}" "-DOUTPUT=${_fx_sounds}"
                        -P "${CMAKE_CURRENT_SOURCE_DIR}/cmake/PackPart.cmake"
                DEPENDS "${FX_STAGE_STAMP}" cmake/PackPart.cmake
                COMMENT "Packing the sound library"
                VERBATIM)
        set(_fx_setup "${FX_PACKAGE_DIR}/${FX_RELEASE_NAME}-Setup.exe")
        add_custom_command(OUTPUT "${_fx_setup}"
                COMMAND "${CMAKE_COMMAND}" -E rm -rf "${_fx_ifw_data}" "${_fx_ifw_sounds}/data"
                COMMAND "${CMAKE_COMMAND}" -E make_directory "${_fx_ifw_data}" "${_fx_ifw_sounds}/data"
                COMMAND "${CMAKE_COMMAND}" -E copy ${_fx_parts} "${_fx_ifw_data}"
                COMMAND "${CMAKE_COMMAND}" -E copy "${_fx_sounds}" "${_fx_ifw_sounds}/data"
                COMMAND "${CMAKE_COMMAND}" -E copy_if_different packaging/windows/control.qs packaging/windows/style.qss
                        assets/branding/YosuVFX.ico assets/branding/YosuVFX.png
                        assets/branding/installer-side.png assets/branding/installer-top.png "${_fx_ifw}/config"
                COMMAND "${CMAKE_COMMAND}" -E copy_if_different packaging/windows/install.qs packaging/windows/options.ui "${_fx_ifw_meta}"
                COMMAND "${CMAKE_COMMAND}" -E copy_if_different packaging/windows/sounds.qs "${_fx_ifw_sounds}/meta"
                # The installer puts the text that was agreed to, in the language of the user, into
                # licenses/ under this name: not that of a file of the program.
                COMMAND "${CMAKE_COMMAND}" -E copy_if_different packaging/EULA.txt "${_fx_ifw_meta}/AcceptedTerms.txt"
                COMMAND "${CMAKE_COMMAND}" -E copy_if_different packaging/EULA_de.txt "${_fx_ifw_meta}/AcceptedTerms_de.txt"
                COMMAND "${FX_LRELEASE_EXECUTABLE}" -silent packaging/windows/de.ts -qm "${_fx_ifw_meta}/de.qm"
                COMMAND "${CMAKE_COMMAND}" -E copy_if_different "${_fx_ifw_meta}/de.qm" "${_fx_ifw}/config"
                COMMAND "${FX_BINARYCREATOR_EXECUTABLE}" --offline-only -c "${_fx_ifw}/config/config.xml"
                        -p "${_fx_ifw}/packages" "${_fx_setup}"
                DEPENDS ${_fx_parts} "${_fx_sounds}" "${_fx_ifw_sounds}/meta/package.xml" ${FX_EULA_FILES} "${_fx_ifw}/config/config.xml" "${_fx_ifw_meta}/package.xml"
                        packaging/windows/control.qs packaging/windows/style.qss packaging/windows/install.qs packaging/windows/sounds.qs packaging/windows/options.ui packaging/windows/de.ts
                        assets/branding/YosuVFX.ico assets/branding/YosuVFX.png
                        assets/branding/installer-side.png assets/branding/installer-top.png
                WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
                COMMENT "Making ${FX_RELEASE_NAME}-Setup.exe"
                VERBATIM)
        add_custom_target(package_installer DEPENDS "${_fx_setup}")
    else()
        message(STATUS "Qt Installer Framework not found: no target package_installer")
    endif()
elseif(APPLE)
    add_custom_target(package_installer
            COMMAND "${CMAKE_COMMAND}" -E create_symlink /Applications "${FX_STAGE_DIR}/Applications"
            COMMAND "${CMAKE_COMMAND}" -E copy ${FX_EULA_FILES} "${FX_STAGE_DIR}"
            COMMAND hdiutil create -volname "Yosu VFX" -srcfolder "${FX_STAGE_DIR}" -ov -format UDZO
                    "${FX_PACKAGE_DIR}/${FX_RELEASE_NAME}.dmg"
            COMMENT "Making ${FX_RELEASE_NAME}.dmg"
            USES_TERMINAL
            VERBATIM)
    add_dependencies(package_installer package_stage)
endif()
