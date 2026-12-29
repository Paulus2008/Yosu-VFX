# Every shader as Metal sees it: the same translator as in MoltenVK (SPIRV-Cross) writes it in
# the Metal language; on a Mac Apple's compiler translates the result as well.
#   cmake -DSPIRV_CROSS=<program> -DSHADERS=<folder> -DOUTPUT=<folder> [-DXCRUN=<program>] -P CheckMetal.cmake
file(GLOB _shaders "${SHADERS}/*.spv")
# MoltenVK offers no ray queries; Macs trace with the compute variant.
list(FILTER _shaders EXCLUDE REGEX "\\.query\\.spv$")
if(NOT _shaders)
    message(FATAL_ERROR "No shaders in ${SHADERS}")
endif()
file(MAKE_DIRECTORY "${OUTPUT}")
set(_faults "")
foreach(_shader IN LISTS _shaders)
    get_filename_component(_name "${_shader}" NAME)
    # Argument buffers in device memory, as MoltenVK needs for the open lists of textures.
    execute_process(COMMAND "${SPIRV_CROSS}" --msl --msl-version 30000 --msl-argument-buffers --msl-argument-buffer-tier 1
            --msl-device-argument-buffer 0 --msl-device-argument-buffer 1 --msl-device-argument-buffer 2 --msl-device-argument-buffer 3
            "${_shader}" --output "${OUTPUT}/${_name}.metal"
            RESULT_VARIABLE _result ERROR_VARIABLE _error)
    if(NOT _result EQUAL 0)
        string(APPEND _faults "\n  ${_name}: ${_error}")
        continue()
    endif()
    if(XCRUN)
        execute_process(COMMAND "${XCRUN}" metal -std=metal3.0 -c "${OUTPUT}/${_name}.metal" -o "${OUTPUT}/${_name}.air"
                RESULT_VARIABLE _result ERROR_VARIABLE _error)
        if(NOT _result EQUAL 0)
            string(APPEND _faults "\n  ${_name} (metal): ${_error}")
        endif()
    endif()
endforeach()
list(LENGTH _shaders _count)
if(_faults)
    message(FATAL_ERROR "Shaders Metal does not take:${_faults}")
endif()
message(STATUS "${_count} shaders translated for Metal")
