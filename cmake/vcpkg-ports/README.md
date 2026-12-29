# Changed vcpkg ports

**These files were modified.** They are not the original ports. The build scripts in the folders beside this file are based on the ports of [vcpkg](https://github.com/microsoft/vcpkg) (Copyright (c) Microsoft Corporation, MIT License: [LICENSE_vcpkg.txt](LICENSE_vcpkg.txt)) and were changed for Yosu VFX. Only the scripts are here; the source code of the libraries is downloaded from their makers and stays under their licenses, whose texts are in the folder [licenses](../../licenses).

| Port | Changed for Yosu VFX |
|---|---|
| alembic | builds with LLVM-MinGW (`std-mutex.diff`) |
| clipper2, glslang, minizip-ng, pystring | built as DLLs, the original allows static libraries only |
| opencolorio | patches for LLVM-MinGW and for pystring as a DLL |
| openvdb | the core alone, without its CMake package |
| shaderc | only the program `glslc`, with glslang inside; used while building, not delivered |
| tbb | patches for MinGW |
| usd | the core as one DLL |

The `.diff` and `.patch` files are the changes to the source code of the libraries. No maker of these libraries endorses Yosu VFX.
