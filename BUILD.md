# Building Yosu VFX

How to build the program, run the tests and make the installer.

- [Build on Windows](#build-on-windows)
- [Tests](#tests)
- [Installer](#installer)
- [Libraries](#libraries)
- [macOS](#macos)
- [Before a release](#before-a-release)
- [When something goes wrong](#when-something-goes-wrong)

## Build on Windows

You need Windows 10 or 11 (64 bit), a graphics card with a current driver for Vulkan 1.3, and free space on the drive (the first build takes about 16 GB, have 25 GB free). There is one way, and it is a handful of commands in a console:

**1. CMake and Git**, once. Open a new console afterwards.

```powershell
winget install Kitware.CMake Git.Git
```

**2. The source code.** Take a short path without spaces, such as `C:\dev`.

```powershell
git clone https://github.com/Paulus2008/Yosu-VFX.git C:\dev\YosuVFX
cd C:\dev\YosuVFX
```

**3. Build.** This one command downloads what is missing, builds the libraries and the program.

```powershell
cmake -P build.cmake
```

**4. Start.**

```powershell
.\build-qt\YosuVFX.exe
```

The first build makes all libraries, OpenUSD, OpenVDB and FFmpeg among them, and takes long: about 40 minutes on a processor with 8 fast cores, some hours on a small one. After that only what changed is built, with the same command. If it was interrupted, start it again: it goes on where it stopped.

What `build.cmake` does:

- It uses Qt 6.12.0, LLVM-MinGW, Ninja and vcpkg if they are on the computer in the right version, and downloads them from their makers otherwise: Qt and its compiler from the server of Qt, without an account.
- Every download has a fixed version and a checksum. vcpkg is taken at the `builtin-baseline` of `vcpkg.json` and brings all other libraries.
- Everything goes into the folder `.deps`. Nothing is installed on the computer; to be rid of it, delete the folder.
- The DLLs, plugins and shaders lie beside `build-qt\YosuVFX.exe`, so it starts without Qt on the `PATH`.

The sound library (about 570 MB) is not in the repository, because the program can make it itself. The program builds and runs without it, only the bundled sounds and music are missing; the package and some audio tests need it. To make it:

```powershell
cmake -DTARGET=make_sound_library -P build.cmake
.\build-qt\make_sound_library.exe resources\audio\library
cmake -P build.cmake                            # puts the sounds beside the program
```

FBX import is optional: configure once more with `cmake build-qt -DFX_UFBX_ROOT=<folder of ufbx>`.

## Tests

```powershell
cmake -DTEST=. -P build.cmake                   # builds the tests and runs everything
cmake "-DTEST=timeline|audio" -P build.cmake    # by name
```

There are 112 tests; [what each one checks](docs/manual/testing.md) is in the manual. Those that draw need a Vulkan device and compare its pictures with calculated values or with a reference on the CPU. Close other programs that use the graphics card first: some suites also measure time. `particle_tier3_stress_tests` needs about 12 GB of free space on the drive of the temporary files.

| Suite | What it checks |
| --- | --- |
| `timeline_*`, `edit_*`, `clip_selection_tests` | the edit, undo, snapping, trim tools |
| `audio_*`, `spatial_audio_tests`, `surround_live_anim_tests` | mixer, clock, panner, limiter, loudness, export |
| `vulkan_*`, `keying_tests`, `zdefocus_tests`, `optical_flow_tests` | GPU kernels against the CPU reference |
| `scene3d_*`, `pathtracing_render_tests`, `text3d_tests` | 3D import, materials, rasterizer, path tracer |
| `simulation_*`, `particle_*`, `liquid_*`, `rbd_*`, `volume_*` | solvers, coupling, memory tiers, pictures |
| `export_*`, `video_decoder_tests`, `exr_aov_tests` | files written and read back |
| `conform_exchange_tests` | EDL, AAF, FCPXML, OTIO |
| `ofx_cryptomatte_python_tests` | OpenFX host, mattes, Python |
| `ui_layout_integrity_tests` | no text is cut off, nothing overlaps |

Switches (environment variables):

| Variable | Effect |
| --- | --- |
| `FX_UI_GRAB=<folder>` | the tests of the interface save pictures |
| `FX_SAVE=<file>.png` | `pathtracing_render_tests` saves a picture to compare |
| `FX_AUDIO_DEVICE_TEST=1` | `audio_mixer_tests` also uses the real output device |
| `FX_AUDIO_TEST_OUTPUT=1` | `audio_import_tests` keeps its files |

## Installer

```powershell
cmake -DTARGET=package_stage -P build.cmake      # installs into build-qt\package\stage and checks it
cmake -DTARGET=package_installer -P build.cmake  # build-qt\package\YosuVFX-<version>-Setup.exe
```

The Qt Installer Framework is downloaded with the first of them if it is not there.

The sound library is a package of its own (`build-qt\package\stage-sounds`): the setup lets the user leave it out. The program then has no page **Sounds**, and the studio demo is silent.

`cmake/FXPackage.cmake` is the only place that says what is delivered:

```text
YosuVFX.exe, *.dll    the program and only the DLLs it really imports
platforms/, styles/   plugins of Qt
resources/            shaders, models, sounds, shortcuts
licenses/             license texts, components.json, THIRD_PARTY_NOTICES.html
docs/                 UserGuide.html, Shortcuts.html
```

`package_stage` first takes the name of your user account out of the paths that compilers write into programs (`tools/neutral_paths`). It stops if a DLL has no entry in `licenses/components.json`, if a license text is missing, if FFmpeg was built with GPL or non-free parts, or if OpenUSD got into the package.

The setup works offline and brings its own uninstaller. Without a window:

```powershell
YosuVFX-<version>-Setup.exe install --root <folder> --accept-licenses --confirm-command desktopShortcut=false
# without the sound library
YosuVFX-<version>-Setup.exe install --root <folder> --accept-licenses --confirm-command soundLibrary=false
```

The USD add-on is a package of its own, because OpenUSD is not delivered with the program:

```powershell
cmake -DTARGET=package_usd_addon -P build.cmake  # build-qt\package\YosuVFX-USD-Addon-<version>.zip
```

It is unpacked into the program folder and lies in `addons/usd`. In the build tree the target `yosu_usd` puts it there. Program and add-on must come from the same build; raise `UsdAddonVersion` when the types they share change.

The icons are made from the SVG files in `assets/branding`: build the target `make_icons`, then run `make_icons assets/branding`.

The version stands in `project()` in `CMakeLists.txt` and in `vcpkg.json`.

## Libraries

They come from vcpkg (`vcpkg.json`, with patched ports in `cmake/vcpkg-ports`) and are found by `cmake/FXLibraries.cmake`. Only the headers of OpenFX are in the source tree (`src/third_party/openfx`).

To add one: an entry in `vcpkg.json`, the link in `cmake/FXLibraries.cmake`, an entry in `licenses/components.json` and its text in `licenses/`.

Good to know:

- **FFmpeg:** Qt Multimedia brings DLLs of the same name without NVENC, AMF and SVT-AV1. `windeployqt` therefore runs with `--no-ffmpeg` and without the media plugins.
- **OpenColorIO, OpenUSD, TBB:** the ports carry small patches for LLVM-MinGW.
- **fastfeat:** SVT-AV1 looks for `fastfeat.dll`, vcpkg names it `libfastfeat.dll`. CMake makes a copy under the expected name.
- **Runtime of the compiler:** CMake takes `libwinpthread-1.dll` and `libomp.dll` from the folder of the compiler.

## macOS

`packaging/macos/build.sh` checks the tools, builds, tests and writes a `.dmg`. It uses the same Vulkan code through MoltenVK. This path has not been run on a Mac yet; on Windows only the translation of the shaders to Metal is tested (`metal_shader_tests`).

## Before a release

1. Raise the version in `CMakeLists.txt` and `vcpkg.json`.
2. Run all tests.
3. Make the installer (see [Installer](#installer)). Install the setup on a clean computer, start it, open a USD file with the add-on, uninstall it.
4. Put the source code of the LGPL libraries (Qt, and FFmpeg with the patches of vcpkg) and of the Qt Installer Framework in exactly these versions beside the download, as `YosuVFX-<version>-Sources.zip`.

## When something goes wrong

| What you see | What helps |
| --- | --- |
| Too little space on the drive | clone to another drive: everything is made inside the folder of the project |
| `cmake` or `git` is not found | open a new console after installing them |
| A download fails | start the same command again; behind a proxy set `HTTPS_PROXY` |
| A library does not build | start it again; the log vcpkg names says why. A short path helps |
| vcpkg builds everything again | the host triplet must stay `x64-mingw-dynamic`: another one changes the hash of every package |
| HEVC or AV1 is missing in the export | another FFmpeg lies beside the program; empty the build folder and build again |
| `Cannot remove target ...` while packing | the old setup is still open |
| Tests do not start | run them through `build.cmake`: it puts Qt and the compiler on the `PATH` |
