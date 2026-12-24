#!/bin/bash
# tools/check_hooks.py has to find every hook that is not made with $modify, also in a file that has a good one.
set -uo pipefail
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
. "$ROOT/tests/tools/expect.sh"
SRC=$(mktemp -d)
trap 'rm -rf "$SRC"' EXIT
mkdir "$SRC/game"

check() { python3 -I "$ROOT/tools/check_hooks.py" "$SRC"; }
GOOD='#include <Geode/modify/CCDirector.hpp>
class $modify(OurDirector, cocos2d::CCDirector) {
    static void onModify(auto& self) { (void)self.setHookPriority("cocos2d::CCDirector::drawScene", 100); }
    void drawScene() { CCDirector::drawScene(); }
};'
echo "$GOOD" > "$SRC/game/frame_hook.cpp"
expect "only \$modify" 0 "ok: 1 files" check
for name in 'installSoundHook();' 'sound.hooked(1);' 'std::function<void()> hook; if (hook) hook();' '#include "game/sound_hook.hpp"'; do
    printf '%s\n%s\n' "$GOOD" "$name" > "$SRC/game/frame_hook.cpp"
    expect "allowed: $name" 0 "ok: 1 files" check
done

# Beside the good hook, on line 6.
for hook in 'auto a = Mod::get()->hook(address, &swap, "cocos2d::CCEGLView::swapBuffers");' 'mod.hook(address, &swap);' \
    'mod->hook<void (*)()>(address, &swap);' 'Mod::get()-> hook (address, &swap);' 'auto way = &Mod::hook<void (*)()>;' \
    'auto a = Hook::create(address, &swap, "swap");' 'auto a = geode::Hook :: create(address, &swap, "swap");' \
    '(void)Mod::get()->claimHook(made);' 'GEODE_MOD_STATIC_HOOK(0x1234, &swap, "swap");' 'tulip::hook::createHook(address);'; do
    printf '%s\n%s\n' "$GOOD" "$hook" > "$SRC/game/frame_hook.cpp"
    expect "refused: $hook" 1 "game/frame_hook.cpp:6: " check
done
printf '%s\nauto a = Mod::get()\n    ->\n    hook(address, &swap);\n' "$GOOD" > "$SRC/game/frame_hook.cpp"
expect "over several lines" 1 "game/frame_hook.cpp:7: " check
echo "$GOOD" > "$SRC/game/frame_hook.cpp"
echo 'inline void f() { Mod::get()->hook(address, &swap); }' > "$SRC/swap.hpp"
expect "in a header" 1 "swap.hpp:1: " check
rm "$SRC/swap.hpp"
expect "a folder without code" 1 "nothing to check" python3 -I "$ROOT/tools/check_hooks.py" "$SRC/nothing"
summary
