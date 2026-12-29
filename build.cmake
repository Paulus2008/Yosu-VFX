# Builds Yosu VFX on Windows with one command, on a computer that has only CMake and Git:
#   cmake -P build.cmake
# What is missing is downloaded from its makers into .deps (Qt, its compiler, Ninja, vcpkg), each in a
# fixed version and checked. vcpkg builds the other libraries there. Nothing is installed on the computer.
# Started again it goes on where it stopped.
#
#   -DTARGET=<targets>   something else than the program, e.g. package_installer
#   -DTEST=<names>       builds the tests, too, and runs those that match; . for all
#   -DBUILD_DIR=<folder> build-qt if not given
#   -DOWN_TOOLS=ON       does not look for a Qt or a vcpkg that is on the computer already
# These go before -P.
cmake_minimum_required(VERSION 3.21)

set(QT 6.12.0)
set(COMPILER llvm-mingw2217_64)
set(TRIPLET x64-mingw-dynamic)
set(FREE_GB 25) # for the first build of the libraries

set(ROOT "${CMAKE_CURRENT_LIST_DIR}")
set(DEPS "${ROOT}/.deps")
if(NOT DEFINED BUILD_DIR)
    set(BUILD_DIR build-qt)
endif()
get_filename_component(BUILD_DIR "${BUILD_DIR}" ABSOLUTE BASE_DIR "${ROOT}")

function(stop)
    list(JOIN ARGN "\n" _text)
    message(FATAL_ERROR "${_text}\n")
endfunction()

function(run what)
    execute_process(COMMAND ${ARGN} RESULT_VARIABLE _result WORKING_DIRECTORY "${ROOT}")
    if(NOT _result EQUAL 0)
        stop("${what} did not work (${_result}); the reason stands above." "The same command goes on from here.")
    endif()
endfunction()

# fetch(<file> <sha256> <address>): a download that is whole and the right one, or none at all.
function(fetch file hash address)
    if(EXISTS "${file}")
        file(SHA256 "${file}" _have)
        if(_have STREQUAL hash)
            return()
        endif()
    endif()
    get_filename_component(_name "${file}" NAME)
    foreach(_try RANGE 1 3)
        message(STATUS "Downloading ${_name}")
        file(DOWNLOAD "${address}" "${file}.part" STATUS _status INACTIVITY_TIMEOUT 60 TLS_VERIFY ON)
        list(GET _status 0 _code)
        list(GET _status 1 _reason)
        if(_code EQUAL 0)
            file(SHA256 "${file}.part" _have)
            if(_have STREQUAL hash)
                file(RENAME "${file}.part" "${file}")
                return()
            endif()
            set(_reason "it is not the expected file (SHA-256 ${_have})")
        endif()
        file(REMOVE "${file}.part")
    endforeach()
    stop("${_name} could not be downloaded: ${_reason}" "from ${address}")
endfunction()

# unpack(<folder> <archive>...): the folder is there only when all of it is.
function(unpack folder)
    message(STATUS "Unpacking ${folder}")
    file(REMOVE_RECURSE "${folder}.part")
    file(MAKE_DIRECTORY "${folder}.part")
    foreach(_archive IN LISTS ARGN)
        file(ARCHIVE_EXTRACT INPUT "${_archive}" DESTINATION "${folder}.part")
    endforeach()
    file(REMOVE_RECURSE "${folder}")
    file(RENAME "${folder}.part" "${folder}")
endfunction()

# --- The computer ---------------------------------------------------------------------

if(NOT CMAKE_HOST_WIN32)
    stop("This builds on Windows. For macOS see packaging/macos/build.sh.")
endif()
find_program(GIT git)
if(NOT GIT)
    stop("Git is missing. Install it, open a new console and start again:" "  winget install Git.Git")
endif()
if(ROOT MATCHES "[^A-Za-z0-9_./:~+-]")
    stop("The libraries do not build in a folder with a space or a special character in its path:" "  ${ROOT}" "Move the source code, e.g. to C:/dev/YosuVFX.")
endif()
string(LENGTH "${ROOT}" _length)
if(_length GREATER 60)
    stop("The path of the source code is too long for the libraries (${_length} characters, at most 60):" "  ${ROOT}" "Move it, e.g. to C:/dev/YosuVFX.")
endif()
file(MAKE_DIRECTORY "${DEPS}/downloads")

# --- Qt and its compiler --------------------------------------------------------------

set(_server "https://download.qt.io/online/qtsdkrepository/windows_x86/desktop")
set(QT_DIR "C:/Qt/${QT}/llvm-mingw_64")
set(COMPILER_DIR "C:/Qt/Tools/${COMPILER}")
if(OWN_TOOLS OR NOT EXISTS "${QT_DIR}/lib/cmake/Qt6Multimedia/Qt6MultimediaConfig.cmake" OR NOT EXISTS "${QT_DIR}/bin/windeployqt.exe")
    set(QT_DIR "${DEPS}/Qt/${QT}/llvm-mingw_64")
endif()
if(OWN_TOOLS OR NOT EXISTS "${COMPILER_DIR}/bin/clang++.exe")
    set(COMPILER_DIR "${DEPS}/Qt/Tools/${COMPILER}")
endif()
if(NOT EXISTS "${QT_DIR}")
    set(_archives "")
    foreach(_module IN ITEMS
            "qtbase:391aa3976b33577f4f953958d58c5112aad1c2c760039c49dc178cb0bd1a7db6"
            "qtsvg:f1905d2ef9b204bbf265adcbbb956e5a79a4436822427f6a98f239ab2d0676ce"
            "qttools:3792ce3d8cc8219d62f9283ae08d72089659a4c121f942ec58cfcf9ef39905a2"
            "qtmultimedia:859a795fcc42891fd03332b99ebd22227806dd24d9ad609c616efad5352e7fa0"
            "qtimageformats:665f75382a667dd3dbabd883a07792a38bac43627fa3f26c506c79056ba6aa08")
        string(REPLACE ":" ";" _module "${_module}")
        list(GET _module 0 _name)
        list(GET _module 1 _hash)
        set(_package "qt.qt6.6120")
        if(_name MATCHES "multimedia|imageformats")
            string(APPEND _package ".addons.${_name}")
        endif()
        fetch("${DEPS}/downloads/${_name}-${QT}.7z" ${_hash}
                "${_server}/qt6_6120/qt6_6120_llvm_mingw/${_package}.win64_llvm_mingw/6.12.0-0-202609280346${_name}-Windows-Windows_11_24H2-Clang-Windows-Windows_11_24H2-X86_64.7z")
        list(APPEND _archives "${DEPS}/downloads/${_name}-${QT}.7z")
    endforeach()
    unpack("${QT_DIR}" ${_archives})
endif()
if(NOT EXISTS "${COMPILER_DIR}")
    fetch("${DEPS}/downloads/${COMPILER}.7z" 4a38f6ec4c491f6763bc058d41a0a72bcbb3c1f86c88d78e5a46b43f6fa880a0
            "${_server}/tools_llvm_mingw2217/qt.tools.win64_llvm_mingw2217/22.1.7-202608200704llvm_mingw2217.7z")
    unpack("${COMPILER_DIR}" "${DEPS}/downloads/${COMPILER}.7z")
endif()

# --- Ninja ----------------------------------------------------------------------------

set(NINJA NOTFOUND)
if(NOT OWN_TOOLS)
    find_program(NINJA ninja)
endif()
if(NOT NINJA)
    set(NINJA "${DEPS}/ninja/ninja.exe")
    if(NOT EXISTS "${NINJA}")
        fetch("${DEPS}/downloads/ninja.7z" f85026ed07850918109f80d82039f1ae3af8e74d26d806bbeb6501c994102a04
                "${_server}/tools_ninja/qt.tools.ninja/1.12.1-202502251256ninja_win64.7z")
        unpack("${DEPS}/ninja" "${DEPS}/downloads/ninja.7z")
    endif()
endif()

# --- The Qt Installer Framework, for the setup only --------------------------------------

if("${TARGET}" MATCHES "package")
    file(GLOB _found "C:/Qt/Tools/QtInstallerFramework/*/bin/binarycreator.exe")
    if((OWN_TOOLS OR NOT _found) AND NOT EXISTS "${DEPS}/ifw")
        fetch("${DEPS}/downloads/ifw-4.7.7z" a8d18072fbcc99362e6972c924beaab4f0fb08a24dde27970de5d55f682f9b6f
                "${_server}/tools_ifw/qt.tools.ifw.47/4.7.0-0-202402150941ifw-win-x86.7z")
        unpack("${DEPS}/ifw" "${DEPS}/downloads/ifw-4.7.7z")
    endif()
endif()

# --- vcpkg in the state vcpkg.json asks for -------------------------------------------

file(READ "${ROOT}/vcpkg.json" _manifest)
string(JSON _commit GET "${_manifest}" builtin-baseline)
set(VCPKG "")
if(NOT OWN_TOOLS)
    foreach(_place IN ITEMS "$ENV{VCPKG_ROOT}" "C:/dev/vcpkg" "C:/vcpkg")
        if(_place AND NOT VCPKG AND EXISTS "${_place}/vcpkg.exe")
            execute_process(COMMAND "${GIT}" -C "${_place}" rev-parse HEAD OUTPUT_VARIABLE _state OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
            if(_state STREQUAL _commit)
                file(TO_CMAKE_PATH "${_place}" VCPKG)
            endif()
        endif()
    endforeach()
endif()
if(NOT VCPKG)
    set(VCPKG "${DEPS}/vcpkg")
    execute_process(COMMAND "${GIT}" -C "${VCPKG}" rev-parse HEAD OUTPUT_VARIABLE _state OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
    if(NOT EXISTS "${VCPKG}/.git" OR NOT _state STREQUAL _commit)
        message(STATUS "Downloading vcpkg")
        run("Making the folder of vcpkg" "${GIT}" init -q "${VCPKG}")
        run("Downloading vcpkg" "${GIT}" -C "${VCPKG}" fetch -q --depth 1 https://github.com/microsoft/vcpkg.git ${_commit})
        run("Unpacking vcpkg" "${GIT}" -C "${VCPKG}" -c advice.detachedHead=false checkout -q -f FETCH_HEAD)
        file(REMOVE "${VCPKG}/vcpkg.exe")
    endif()
    if(NOT EXISTS "${VCPKG}/vcpkg.exe")
        file(TO_NATIVE_PATH "${VCPKG}/bootstrap-vcpkg.bat" _bootstrap)
        run("Starting vcpkg" cmd /c "${_bootstrap}" -disableMetrics)
    endif()
endif()

# --- Build ----------------------------------------------------------------------------

file(TO_NATIVE_PATH "${COMPILER_DIR}/bin;${QT_DIR}/bin" _path)
set(ENV{PATH} "${_path};$ENV{PATH}")
set(ENV{VCPKG_ROOT} "${VCPKG}")
if(DEFINED TEST)
    set(_testing ON)
else()
    set(_testing OFF)
endif()
if(NOT EXISTS "${BUILD_DIR}/CMakeCache.txt")
    # Asked of Windows, as CMake does not know it.
    string(SUBSTRING "${ROOT}" 0 1 _drive)
    execute_process(COMMAND powershell -NoProfile -Command "[int]((Get-PSDrive ${_drive}).Free / 1GB)" OUTPUT_VARIABLE _free OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
    if(_free MATCHES "^[0-9]+$" AND _free LESS FREE_GB)
        stop("The first build needs ${FREE_GB} GB on drive ${_drive}:, ${_free} GB are free.")
    endif()
    message(STATUS "The first time all libraries are built. That takes long; the next time they are there.")
endif()
run("The configuration" "${CMAKE_COMMAND}" -S "${ROOT}" -B "${BUILD_DIR}" -G Ninja
        -DCMAKE_BUILD_TYPE=Release
        "-DCMAKE_MAKE_PROGRAM=${NINJA}"
        "-DCMAKE_TOOLCHAIN_FILE=${VCPKG}/scripts/buildsystems/vcpkg.cmake"
        "-DVCPKG_OVERLAY_TRIPLETS=${VCPKG}/triplets/community"
        -DVCPKG_TARGET_TRIPLET=${TRIPLET}
        -DVCPKG_HOST_TRIPLET=${TRIPLET} # another one changes the hash of every package
        "-DCMAKE_PREFIX_PATH=${QT_DIR}"
        "-DCMAKE_CXX_COMPILER=${COMPILER_DIR}/bin/clang++.exe"
        -DBUILD_TESTING=${_testing})
if(DEFINED TARGET)
    run("The build" "${CMAKE_COMMAND}" --build "${BUILD_DIR}" --target ${TARGET})
else()
    run("The build" "${CMAKE_COMMAND}" --build "${BUILD_DIR}")
    file(TO_NATIVE_PATH "${BUILD_DIR}/YosuVFX.exe" _program)
    message(STATUS "Done: ${_program}")
endif()
if(DEFINED TEST)
    get_filename_component(_bin "${CMAKE_COMMAND}" DIRECTORY)
    run("A test" "${_bin}/ctest" --test-dir "${BUILD_DIR}" --output-on-failure -R "${TEST}")
endif()
