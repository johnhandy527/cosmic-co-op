#!/usr/bin/env bash
# Build just the pinned shader translator with the existing host CMake.
# Homebrew no longer supplies Intel macOS bottles and may rebuild CMake itself.
set -euo pipefail
if [[ $# -ne 2 ]]; then
    echo "Usage: bash tools/install_spirv_cross.sh <work-directory> <install-prefix>" >&2
    exit 2
fi
for tool in git cmake; do
    command -v "$tool" >/dev/null || {
        echo "Missing $tool. Install Git and CMake 3.24+ (plus a C++ compiler) before running this script." >&2
        exit 1
    }
done
work="$1"
prefix="$2"
# KhronosGroup/SPIRV-Cross vulkan-sdk-1.4.309.0, pinned independently of moving tags.
revision=2c32b6bf86f3c4a5539aa1f0bacbd59fe61759cf
mkdir -p "$work" "$prefix"
work="$(cd "$work" && pwd)"
prefix="$(cd "$prefix" && pwd)"
source="$work/source"
if [[ ! -d "$source/.git" ]]; then
    git init "$source"
fi
if ! git -C "$source" cat-file -e "$revision^{commit}" 2>/dev/null; then
    git -C "$source" fetch --depth=1 https://github.com/KhronosGroup/SPIRV-Cross.git "$revision"
fi
git -C "$source" checkout --detach "$revision"
[[ "$(git -C "$source" rev-parse HEAD)" == "$revision" ]]
cmake --version
cmake -S "$source" -B "$work/build" \
    -DCMAKE_BUILD_TYPE=Release -DCMAKE_INSTALL_PREFIX="$prefix" \
    -DSPIRV_CROSS_ENABLE_TESTS=OFF -DSPIRV_CROSS_SHARED=OFF \
    -DSPIRV_CROSS_CLI=ON -DSPIRV_CROSS_STATIC=ON \
    -DSPIRV_CROSS_ENABLE_GLSL=ON -DSPIRV_CROSS_ENABLE_HLSL=ON \
    -DSPIRV_CROSS_ENABLE_MSL=ON -DSPIRV_CROSS_ENABLE_CPP=ON \
    -DSPIRV_CROSS_ENABLE_REFLECT=ON -DSPIRV_CROSS_ENABLE_UTIL=ON \
    -DSPIRV_CROSS_ENABLE_C_API=OFF
cmake --build "$work/build" --config Release --parallel 3
cmake --install "$work/build" --config Release
test -x "$prefix/bin/spirv-cross"
echo "Installed SPIRV-Cross $revision at $prefix/bin/spirv-cross"
