#!/bin/bash
# Compiles src/core and src/android for every kind of phone, the emulator's included.
# Usage: build.sh <folder for the results>
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
OUT=${1:?Usage: build.sh <folder for the results>}
NDK=${ANDROID_NDK_ROOT:-/opt/android/android-ndk-r29}
for ABI in arm64-v8a armeabi-v7a x86_64; do
    cmake --log-level=WARNING -S "$HERE" -B "$OUT/$ABI" -G Ninja -DCMAKE_TOOLCHAIN_FILE="$NDK/build/cmake/android.toolchain.cmake" \
        -DANDROID_ABI=$ABI -DANDROID_PLATFORM=android-23 -DANDROID_STL=c++_shared -DCMAKE_BUILD_TYPE=Release
    cmake --build "$OUT/$ABI" -j "${JOBS:-6}"
done
