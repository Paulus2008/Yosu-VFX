# SPIRV-Tools comes from vcpkg, under the names shaderc uses.
set(SHADERC_SPIRV_TOOLS_DIR "" CACHE STRING "unused")
if(NOT TARGET SPIRV-Tools)
    find_package(SPIRV-Tools CONFIG REQUIRED)
    add_library(SPIRV-Tools ALIAS SPIRV-Tools-static) # as linked by SPIRV-Tools-opt
    find_package(SPIRV-Tools-opt CONFIG REQUIRED)
endif()
