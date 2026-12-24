#!/bin/bash
# tools/check_symbols.sh has to stop at a library that Android 7 could not load, and at a hook on a function that is too short.
# The libraries are tiny ones made here with the NDK. The game's functions and their lengths are the real ones, from the SDK.
set -uo pipefail
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
. "$ROOT/tests/tools/expect.sh"
CLANG=${ANDROID_NDK_ROOT:-/opt/android/android-ndk-r29}/toolchains/llvm/prebuilt/linux-x86_64/bin/clang++
WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT

# <code> <flags>...: makes a library of it for $TARGET and checks that
library() {
    local code=$1
    shift
    echo "$code" | "$CLANG" --target="$TARGET" -shared -fPIC -x c++ - -o "$WORK/lib.so" "$@" &&
        bash "$ROOT/tools/check_symbols.sh" "$WORK/lib.so"
}
# <function> <parameters> [more code]: a library with the line that Geode's $modify leaves for a hook on it
hook() {
    local address="addresser::getVirtual(Resolve<$2>::func(&$1))"
    library "extern const char mark[] = \"[GEODE_MODIFY_NAME] $1 [GEODE_MODIFY_ADDRESS] $address [GEODE_MODIFY_END]\"; ${3:-}"
}

NEW='extern "C" int AMediaCodec_createInputSurface(void*, void**); int f() { void* s; return AMediaCodec_createInputSurface(0, &s); }'
# The kind of phone, and how many bytes CCEaseElasticInOut::create with one parameter and CCEGLView::swapBuffers have there.
for PHONE in "aarch64-linux-android23 8 4" "armv7a-linux-androideabi23 12 2"; do
    read -r TARGET CREATE SWAP <<< "$PHONE"
    expect "$TARGET: old functions" 0 "symbols, not found anywhere:" library 'extern "C" int getpid(); int f() { return getpid(); }'
    expect "$TARGET: a function from API 26" 1 "not found anywhere: AMediaCodec_createInputSurface" library "$NEW" -lmediandk
    expect "$TARGET: the same, but weak" 1 "not found anywhere: AMediaCodec_createInputSurface" library "__attribute__((weak)) $NEW" -lmediandk
    expect "$TARGET: a library nobody asked for" 1 "not found anywhere: AMediaExtractor_new" \
        library 'extern "C" void* AMediaExtractor_new(); void* f() { return AMediaExtractor_new(); }'
    expect "$TARGET: a system library from API 26" 1 "needs libaaudio.so, " \
        library 'extern "C" int AAudio_createStreamBuilder(void**); int f() { void* b; return AAudio_createStreamBuilder(&b); }' \
        --target="${TARGET/%23/26}" -laaudio

    expect "$TARGET: a good hook" 0 "hooks 1 functions of the game, the shortest is cocos2d::CCDirector::drawScene()" hook cocos2d::CCDirector::drawScene ""
    expect "$TARGET: a function that is too short" 1 "too short to hook: cocos2d::CCEGLView::swapBuffers() has $SWAP bytes" \
        hook cocos2d::CCEGLView::swapBuffers ""
    expect "$TARGET: one of two with that name, the long one" 0 "hooks 1 functions" \
        hook cocos2d::CCEaseElasticInOut::create "cocos2d::CCActionInterval*, float"
    expect "$TARGET: one of two with that name, the short one" 1 "create(cocos2d::CCActionInterval*) has $CREATE bytes" \
        hook cocos2d::CCEaseElasticInOut::create "cocos2d::CCActionInterval*"
    expect "$TARGET: when the parameters do not tell which one, the shortest counts" 1 "create(Interval) has $CREATE bytes" \
        hook cocos2d::CCEaseElasticInOut::create "Interval"
    expect "$TARGET: a function the game does not have" 1 "not in the game: PlayLayer::fly()" hook PlayLayer::fly ""
    expect "$TARGET: a mark that looks different" 1 "not in the game: [GEODE_MODIFY_NAME] PlayLayer::resetLevel at 0x123" \
        library 'extern const char mark[] = "[GEODE_MODIFY_NAME] PlayLayer::resetLevel at 0x123";'
    expect "$TARGET: a constructor or destructor" 1 "hooks a constructor or destructor" library 'extern const char name[] = "PlayLayer::PlayLayer";'
    # Geode writes the whole name twice, with the namespace.
    twice=cocos2d::CCTextureCache::cocos2d::CCTextureCache
    expect "$TARGET: one of a class in a namespace" 1 "how long those are: $twice" library "extern const char name[] = \"$twice\";"
    expect "$TARGET: the same beside a good hook" 1 "how long those are: $twice" \
        hook cocos2d::CCDirector::drawScene "" "extern const char name[] = \"$twice\";"
    expect "$TARGET: a name that only looks like one" 0 "hooks 1 functions" \
        hook cocos2d::CCDirector::drawScene "" 'extern const char name[] = "cocos2d::CCTextureCache::CCTexture";'
    expect "$TARGET: hooks without any mark" 1 "it makes hooks, but" \
        library 'namespace geode { struct Hook { static void create(); }; } void f() { geode::Hook::create(); }'
done

echo "no library" > "$WORK/text"
expect "not a library" 1 "not a library for a phone" bash "$ROOT/tools/check_symbols.sh" "$WORK/text"
expect "no such file" 1 "not a library for a phone" bash "$ROOT/tools/check_symbols.sh" "$WORK/nothing"
summary
