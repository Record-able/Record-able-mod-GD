#!/bin/bash
# Builds and signs the test app in Ubuntu, without Gradle. The last line is the finished file.
# Usage: build.sh <output folder> [kind of phone]...      x86_64 for the emulator when none is given, or arm64-v8a, armeabi-v7a
# It compiles 6 files at once, or as many as the environment variable JOBS says.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
OUT=$(realpath -m "${1:?Usage: build.sh <output folder> [kind of phone]...}")
shift
PHONES=("$@")
[ $# -gt 0 ] || PHONES=(x86_64)
NDK=${ANDROID_NDK_ROOT:-/opt/android/android-ndk-r29}
TOOLS=/opt/android/sdk/build-tools/35.0.0
ANDROID=/opt/android/sdk/platforms/android-35/android.jar
LLVM=$NDK/toolchains/llvm/prebuilt/linux-x86_64
BUILD=/root/build/$(basename "$ROOT")-testapp  # on Ubuntu's own disk, /mnt/c is slow
COPY=$BUILD/source                             # what is built, see copy_tree.sh
APK=$BUILD/apk                                 # what goes into the app

bash "$ROOT/tools/copy_tree.sh" "$ROOT" "$COPY"
rm -rf "$APK" "$BUILD/classes"
mkdir -p "$APK/lib" "$BUILD/classes" "$BUILD/assets" "$OUT"

for PHONE in "${PHONES[@]}"; do
    case $PHONE in
        x86_64) TRIPLE=x86_64-linux-android ;;
        arm64-v8a) TRIPLE=aarch64-linux-android ;;
        armeabi-v7a) TRIPLE=arm-linux-androideabi ;;
        *) echo "unknown kind of phone: $PHONE" >&2; exit 1 ;;
    esac
    cmake --log-level=WARNING -S "$COPY/testapp" -B "$BUILD/$PHONE" -G Ninja -DCMAKE_TOOLCHAIN_FILE="$NDK/build/cmake/android.toolchain.cmake" \
        -DANDROID_ABI="$PHONE" -DANDROID_PLATFORM=android-23 -DANDROID_STL=c++_shared -DCMAKE_BUILD_TYPE=RelWithDebInfo
    cmake --build "$BUILD/$PHONE" -j "${JOBS:-6}"
    mkdir "$APK/lib/$PHONE"
    cp "$LLVM/sysroot/usr/lib/$TRIPLE/libc++_shared.so" "$APK/lib/$PHONE/"
    "$LLVM/bin/llvm-strip" --strip-debug -o "$APK/lib/$PHONE/libgdrtest.so" "$BUILD/$PHONE/libgdrtest.so"
done

# The sample video takes a while, so it is only made when it is missing or its maker has changed.
MAKER=$COPY/tools/make_test_video.py
if ! [ "$BUILD/assets/sample.mp4" -nt "$MAKER" ]; then
    python3 -I "$MAKER" "$BUILD/sample.mp4"
    mv "$BUILD/sample.mp4" "$BUILD/assets/"
fi

find "$COPY/testapp/java" -name '*.java' -print0 | xargs -0 javac --release 11 -Xlint:all,-options -Werror -classpath "$ANDROID" -d "$BUILD/classes"
find "$BUILD/classes" -name '*.class' -print0 | xargs -0 "$TOOLS/d8" --release --min-api 26 --lib "$ANDROID" --output "$APK"
"$TOOLS/aapt2" link -I "$ANDROID" --manifest "$COPY/testapp/AndroidManifest.xml" -A "$BUILD/assets" -o "$BUILD/base.apk"
(cd "$APK" && zip -q -r "$BUILD/base.apk" classes.dex lib)
"$TOOLS/zipalign" -f -P 16 4 "$BUILD/base.apk" "$BUILD/aligned.apk"
# A key of its own for every copy of the project, worth nothing outside of it.
KEY=$BUILD/test.keystore
[ -f "$KEY" ] || keytool -genkeypair -keystore "$KEY" -storetype PKCS12 -storepass testing -alias test -keyalg RSA -keysize 2048 \
    -validity 10000 -dname "CN=GDR test" 2> /dev/null
"$TOOLS/apksigner" sign --ks "$KEY" --ks-pass pass:testing --min-sdk-version 26 --out "$OUT/gdr-test.apk" "$BUILD/aligned.apk"
rm -f "$OUT/gdr-test.apk.idsig"
echo "$OUT/gdr-test.apk"
