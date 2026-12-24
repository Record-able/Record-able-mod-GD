#!/bin/bash
# Checks what build.sh made: a phone with Android 7 has to be able to load it.
# Usage: check.sh <folder with the results>
set -euo pipefail
TOOLS=$(cd "$(dirname "$0")/../../tools" && pwd)
for ABI in arm64-v8a armeabi-v7a x86_64; do
    echo "$ABI"
    bash "$TOOLS/check_symbols.sh" "${1:?Usage: check.sh <folder with the results>}/$ABI/libgdr_phone.so"
done
echo "3 kinds of phone, API 23"
