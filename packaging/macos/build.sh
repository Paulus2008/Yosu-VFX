#!/bin/bash
# Builds, tests and packs Yosu VFX on a Mac: build-mac/package/YosuVFX-<version>.dmg
#
#   packaging/macos/build.sh
#
# Needs Xcode's command line tools, CMake, Ninja, Qt 6.12.0, the Vulkan SDK with
# MoltenVK, and vcpkg. Where they are is taken from the environment:
#   QT_ROOT                 default ~/Qt/6.12.0/macos
#   VULKAN_SDK              set by setup-env.sh of the SDK
#   VCPKG_ROOT              default ~/vcpkg
#   FX_CODESIGN_IDENTITY    "Developer ID Application: ..."; without it the program
#                           is signed ad hoc and runs without a warning on this Mac only
set -euo pipefail

cd "$(dirname "$0")/../.."
fail() { echo "error: $*" >&2; exit 1; }

[ "$(uname -s)" = Darwin ] || fail "a .dmg can only be made on macOS (codesign, hdiutil, macdeployqt)"
QT_ROOT="${QT_ROOT:-$HOME/Qt/6.12.0/macos}"
VCPKG_ROOT="${VCPKG_ROOT:-$HOME/vcpkg}"
xcode-select -p >/dev/null 2>&1 || fail "Xcode's command line tools are missing: xcode-select --install"
for tool in cmake ninja; do
    command -v "$tool" >/dev/null || fail "$tool is missing"
done
[ -x "$QT_ROOT/bin/macdeployqt" ] || fail "no Qt 6.12.0 in $QT_ROOT (set QT_ROOT)"
[ -n "${VULKAN_SDK:-}" ] || fail "VULKAN_SDK is not set: source setup-env.sh of the Vulkan SDK"
[ -x "$VCPKG_ROOT/vcpkg" ] || fail "no vcpkg in $VCPKG_ROOT (set VCPKG_ROOT, run bootstrap-vcpkg.sh)"

# Shared libraries: FFmpeg and Qt are LGPL and have to stay replaceable.
case "$(uname -m)" in
    arm64) triplet=arm64-osx-dynamic ;;
    *) triplet=x64-osx-dynamic ;;
esac

export VULKAN_SDK
cmake -S . -B build-mac -G Ninja \
    -DCMAKE_BUILD_TYPE=Release \
    -DCMAKE_TOOLCHAIN_FILE="$VCPKG_ROOT/scripts/buildsystems/vcpkg.cmake" \
    -DVCPKG_TARGET_TRIPLET="$triplet" \
    -DVCPKG_HOST_TRIPLET="$triplet" \
    -DVCPKG_OVERLAY_TRIPLETS="$VCPKG_ROOT/triplets/community" \
    -DCMAKE_PREFIX_PATH="$QT_ROOT" \
    -DFX_CODESIGN_IDENTITY="${FX_CODESIGN_IDENTITY:--}"
cmake --build build-mac
ctest --test-dir build-mac -j 4 --output-on-failure
cmake --build build-mac --target package_installer
ls -l build-mac/package/*.dmg
