#!/bin/bash
# Checks and builds a Geode mod for both kinds of Android phone inside Ubuntu and joins them into one .geode file.
# Usage: build_mod.sh <mod folder> <output folder>
# The last line is BUILT and the file, or NOT BUILT, and then the exit code is not 0.
# It compiles 6 files at once, or as many as the environment variable JOBS says.
# For this project, build/symbols keeps the libraries with their debug information, to read crash dumps with.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
SRC=$(realpath "${1:?Usage: build_mod.sh <mod folder> <output folder>}")
OUT=$(realpath -m "${2:?Usage: build_mod.sh <mod folder> <output folder>}")
export GEODE_SDK=/opt/geode
export GEODE_BINDINGS_REPO_PATH=/opt/geode-bindings
export ANDROID_NDK_ROOT=/opt/android/android-ndk-r29
export CPM_SOURCE_CACHE=/root/.cache/cpm
BUILD=/root/build/$(basename "$SRC")  # and the kind of phone. On Ubuntu's own disk, /mnt/c is slow
COPY=$BUILD-source                    # what is built, see copy_tree.sh
JOBS=${JOBS:-6}
PHONES="android64:arm64-v8a android32:armeabi-v7a"

WORK=$(mktemp -d)
finish() {
  [ $? = 0 ] || echo "NOT BUILT"
  rm -rf "$WORK"
}
trap finish EXIT

# The last package goes first, so that nobody takes it for this one when something below fails. If mod.json cannot be read, its
# check below says why.
read -r ID VERSION < <(python3 -I -c 'import json, sys; mod = json.load(open(sys.argv[1], encoding="utf-8")); print(mod["id"], mod["version"])' \
  "$SRC/mod.json" 2> /dev/null) || true
[ -z "$ID" ] || rm -f "$OUT/$ID.geode"

echo "== checks"
# The rules for our texts do not bind a throwaway mod such as the one in probe.
if [ "$SRC" -ef "$ROOT" ]; then python3 -I "$ROOT/tools/check_text.py" "$ROOT"; fi
python3 -I "$ROOT/tools/check_mod_json.py" "$SRC/mod.json" "$SRC/src"
python3 -I "$ROOT/tools/check_hooks.py" "$SRC/src"
bash "$ROOT/tools/copy_tree.sh" "$SRC" "$COPY"

for PAIR in $PHONES; do
  PHONE=${PAIR%%:*}
  echo "== $PHONE"
  cmake --log-level=NOTICE -Wno-dev -S "$COPY" -B "$BUILD-$PHONE" -G Ninja \
    -DCMAKE_TOOLCHAIN_FILE="$ANDROID_NDK_ROOT/build/cmake/android.toolchain.cmake" \
    -DANDROID_ABI="${PAIR##*:}" -DANDROID_PLATFORM=android-23 -DANDROID_STL=c++_shared \
    -DCMAKE_BUILD_TYPE=Release -DCMAKE_CXX_SCAN_FOR_MODULES=OFF -DGEODE_DONT_INSTALL_MODS=ON
  cmake --build "$BUILD-$PHONE" -j "$JOBS" 2>&1 | sed -u "s|$COPY/|$SRC/|g"  # messages name the file to edit, not its copy
  bash "$ROOT/tools/check_symbols.sh" "$BUILD-$PHONE/$ID.$PHONE.so"
done

echo "== package"
# The first package given is the one that receives the others.
cp "$BUILD-android64/$ID.geode" "$WORK/"
geode package merge "$WORK/$ID.geode" "$BUILD-android32/$ID.geode"
unzip -l "$WORK/$ID.geode" | tee "$WORK/content"
for PAIR in $PHONES; do
  grep -qF " $ID.${PAIR%%:*}.so" "$WORK/content" || { echo "the package has no library for ${PAIR%%:*}"; exit 1; }
done
if [ "$SRC" -ef "$ROOT" ]; then
  python3 -I "$ROOT/tools/check_package.py" "$WORK/$ID.geode"
  for PAIR in $PHONES; do
    mkdir -p "$ROOT/build/symbols/$VERSION/${PAIR##*:}"
    cp "$BUILD-${PAIR%%:*}"/*.unstripped.so "$ROOT/build/symbols/$VERSION/${PAIR##*:}/"
  done
fi
mkdir -p "$OUT"
mv "$WORK/$ID.geode" "$OUT/$ID.geode"
echo "BUILT $OUT/$ID.geode"
