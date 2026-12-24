#!/bin/bash
# Stops at a library that a phone could not load, and at a hook on a function of the game that is too short for one.
# Usage: check_symbols.sh <library>
#
# Loading: every symbol the library needs has to be in one of the libraries it names. The game, FMOD and Geode come from the
# SDK, Android's own libraries from API 23. A newer function has to be looked up at run time, a weak symbol will not do. We have
# no phone or emulator with Android 7, so nothing else shows that the mod loads there.
#
# Hooks: Geode writes a jump of up to 16 bytes (arm64) or 8 (armv7) over the beginning of a function. In a function that is too
# short it would run into the next one. $modify leaves a line with the function in the library, so there is no list to keep here.
# A hook made in another way leaves none, and this script cannot see it: check_hooks.py refuses those in the sources.
set -euo pipefail
export LC_ALL=C
LIBRARY=${1:?Usage: check_symbols.sh <library>}
NAME=$(basename "$LIBRARY")
SDK=${GEODE_SDK:-/opt/geode}
NDK=${ANDROID_NDK_ROOT:-/opt/android/android-ndk-r29}/toolchains/llvm/prebuilt/linux-x86_64
WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT

GOOD=yes
bad() { echo "$NAME: $1"; GOOD=no; }
readelf() { "$NDK/bin/llvm-readelf" -W "$@" 2> /dev/null; }  # it complains about the SDK's copy of the game, which is only a table

case $(readelf -h "$LIBRARY" | sed -n 's/^ *Machine: *//p') in
    AArch64) GAME=$SDK/loader/include/link/android64 SYSTEM=$NDK/sysroot/usr/lib/aarch64-linux-android SHORTEST=24 ;;
    ARM) GAME=$SDK/loader/include/link/android32 SYSTEM=$NDK/sysroot/usr/lib/arm-linux-androideabi SHORTEST=16 ;;
    *X86-64) GAME=/none SYSTEM=$NDK/sysroot/usr/lib/x86_64-linux-android SHORTEST=0 ;;  # the emulator, without the game
    *) bad "not a library for a phone"; exit 1 ;;
esac

# What it needs, and what the libraries it names have. libc++_shared.so is part of the launcher, which has a newer one than ours.
readelf --dyn-syms "$LIBRARY" | awk '$7 == "UND" && $8 != "" {sub(/@.*/, "", $8); print $8}' | sort -u > "$WORK/needs"
: > "$WORK/has"
for needed in $(readelf -d "$LIBRARY" | sed -nE 's/.*\(NEEDED\).*\[(.*)\].*/\1/p'); do
    for file in "$GAME/$needed" "$SDK/bin/$(< "$SDK/VERSION")/$needed" "$SYSTEM/23/$needed" "$SYSTEM/$needed" ""; do
        [ ! -f "$file" ] || break
    done
    [ -n "$file" ] || { bad "needs $needed, which API 23 does not have"; continue; }
    readelf --dyn-syms "$file" | awk '$1 ~ /^[0-9]+:$/ && $7 != "UND" {sub(/@.*/, "", $8); print $8}' >> "$WORK/has"
done
missing=$(comm -23 "$WORK/needs" <(sort -u "$WORK/has") | paste -sd' ')
echo "$NAME: needs $(wc -l < "$WORK/needs") symbols, not found anywhere: $missing"
[ -z "$missing" ] || GOOD=no

# The hooks, as Class::function(parameters). A line that does not look as expected stays whole, and is then not found in the game.
"$NDK/bin/llvm-strings" "$LIBRARY" > "$WORK/strings"
sed -nE '/\[GEODE_MODIFY_NAME\]/{s/.*\[GEODE_MODIFY_NAME\] ([^ ]+) \[GEODE_MODIFY_ADDRESS\] .*Resolve<(.*)>::func\(.*/\1(\2)/;p}' \
    "$WORK/strings" | sort -u > "$WORK/hooks"
# Constructors and destructors have no such line, only the whole name of the class twice, as in PlayLayer::PlayLayer or
# cocos2d::CCNode::cocos2d::CCNode, and the SDK lacks most of them.
for name in $(grep -E '^([A-Za-z0-9_]+(::[A-Za-z0-9_]+)*)::\1$' "$WORK/strings" | sort -u); do
    bad "hooks a constructor or destructor, and the SDK does not say how long those are: $name"
done

if [ -s "$WORK/hooks" ]; then
    # The length of every function in the game and in FMOD, and then of the hooked ones. When a hook's parameters are written in
    # another way than in the game, and several functions have that name, the shortest of them counts.
    { readelf --dyn-syms --demangle "$GAME/libcocos2dcpp.so" "$GAME/libfmod.so" || true; } |
        sed -nE 's/^ *[0-9]+: +[0-9a-f]+ +([0-9]+) FUNC +[A-Z]+ +[A-Z]+ +[0-9]+ (.*)$/\1\t\2/p' | sed 's/ const$//' > "$WORK/game"
    awk -F '\t' '
        function shorter(a, b) { return a == "" || b + 0 < a + 0 ? b : a }
        NR == FNR { name = $2; sub(/\(.*/, "", name); exact[$2] = shorter(exact[$2], $1); any[name] = shorter(any[name], $1); next }
        { name = $1; sub(/\(.*/, "", name); print ($1 in exact ? exact[$1] : name in any ? any[name] : "none") "\t" $1 }
    ' "$WORK/game" "$WORK/hooks" | sort -n > "$WORK/lengths"
    while IFS=$'\t' read -r bytes hook; do
        if [ "$bytes" = none ]; then bad "not in the game: $hook"
        elif [ "$bytes" -lt $SHORTEST ]; then bad "too short to hook: $hook has $bytes bytes, $SHORTEST is the least"; fi
    done < "$WORK/lengths"
    [ $GOOD = no ] ||
        echo "$NAME: hooks $(wc -l < "$WORK/lengths") functions of the game, the shortest is $(awk -F '\t' 'NR == 1 {print $2 " with " $1 " bytes"}' "$WORK/lengths")"
elif grep -q '^_ZN5geode4Hook6create' "$WORK/needs"; then
    bad "it makes hooks, but has no line of \$modify that says which. Did Geode's Modify.hpp change?"
fi
[ $GOOD = yes ]
